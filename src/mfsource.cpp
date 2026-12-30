// Media Foundation media source for the PS3 Eye: what Windows' Frame Server loads as a "custom media source"
// when the camera's driver INF names this DLL's class (CustomCaptureSourceClsid), so the Windows Camera app and
// other Media Foundation apps can use the camera. Built as ps3eye-mfsource.dll.
//
// One video stream, NV12 and YUY2 in every mode the DirectShow filter offers, from the same camera, processing
// and automatic exposure / white balance code. Frames are processed row by row as they arrive (as in the filter),
// and delivered only when the consumer has asked for one; automatic exposure runs on every frame.
//
// Under Frame Server (a service account) settings.cpp reads the shared copy of the user's settings, shading map
// and dark frames, which their apps keep up to date. shortcut: one copy per PC, so with several Windows users the
// last one to save wins; per-user copies if that ever matters.
#include <windows.h>
#include <unknwn.h>  // before ks.h, which declares IKsControl only once IUnknown is known
#include <initguid.h>  // defines the MF and KS GUIDs used here (selectany)
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>  // IKsControl for user mode
#include <avrt.h>
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include "ps3eye.h"
#include "image.h"
#include "settings.h"
#include "tasks.h"

// {6E2A4C63-7F3B-4E0B-9B52-3D0C2E5A9E01}: the class Frame Server creates (CustomCaptureSourceClsid).
DEFINE_GUID(CLSID_PS3EyeMediaSource, 0x6e2a4c63, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);

static std::atomic<long> g_objects{0}, g_locks{0};
static HMODULE g_module;

struct Mode { int w, fps, h = w * 3 / 4; };
static const Mode kModes[] = {  // the DirectShow filter's list (filter.cpp); the first is the default
    {640, 60}, {640, 75}, {640, 50}, {640, 40}, {640, 30}, {640, 15},
    {320, 187}, {320, 150}, {320, 125}, {320, 100}, {320, 93}, {320, 75}, {320, 60}, {320, 30}, {640, 90}, {640, 33}, {320, 225},
    {640, 120}, {640, 100}, {320, 375}, {320, 300}, {320, 250},
    {640, 60, 360}, {640, 75, 360}, {640, 50, 360}, {640, 30, 360}, {640, 90, 360}, {640, 100, 360}, {640, 120, 360},
    {640, 60, 400}, {640, 75, 400}, {640, 50, 400}, {640, 30, 400}, {640, 90, 400}, {640, 100, 400}, {640, 120, 400}};

static HRESULT makeType(const Mode &m, const GUID &sub, IMFMediaType **out) {
    IMFMediaType *t;
    HRESULT hr = MFCreateMediaType(&t);
    if (FAILED(hr)) return hr;
    const int h = m.h;
    const bool nv12 = sub == MFVideoFormat_NV12;
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, sub);
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, m.w, h);
    MFSetAttributeRatio(t, MF_MT_FRAME_RATE, m.fps, 1);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    t->SetUINT32(MF_MT_DEFAULT_STRIDE, nv12 ? m.w : m.w * 2);
    t->SetUINT32(MF_MT_SAMPLE_SIZE, nv12 ? m.w * h * 3 / 2 : m.w * h * 2);
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);  // the processor's YUV is studio range
    *out = t;
    return S_OK;
}

class Source;

class Stream : public IMFMediaStream2 {
public:
    Stream(Source *src, IMFStreamDescriptor *sd);
    ~Stream();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID iid, void **p) override {
        if (!p) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_IMFMediaEventGenerator || iid == IID_IMFMediaStream || iid == IID_IMFMediaStream2)
            *p = static_cast<IMFMediaStream2 *>(this);
        else { *p = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { ULONG r = --refs_; if (!r) delete this; return r; }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **e) override {
        IMFMediaEventQueue *q;
        { std::lock_guard<std::mutex> lk(lock_); if (!queue_) return MF_E_SHUTDOWN; q = queue_; q->AddRef(); }
        HRESULT hr = q->GetEvent(flags, e);  // may block: not under the lock
        q->Release();
        return hr;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *st) override { std::lock_guard<std::mutex> lk(lock_); return queue_ ? queue_->BeginGetEvent(cb, st) : MF_E_SHUTDOWN; }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override { std::lock_guard<std::mutex> lk(lock_); return queue_ ? queue_->EndGetEvent(r, e) : MF_E_SHUTDOWN; }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override { std::lock_guard<std::mutex> lk(lock_); return queue_ ? queue_->QueueEventParamVar(t, g, s, v) : MF_E_SHUTDOWN; }

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource **s) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **sd) override {
        std::lock_guard<std::mutex> lk(lock_);
        if (!queue_) return MF_E_SHUTDOWN;
        *sd = sd_;
        sd_->AddRef();
        return S_OK;
    }
    STDMETHODIMP RequestSample(IUnknown *token) override {
        std::lock_guard<std::mutex> lk(lock_);
        if (!queue_) return MF_E_SHUTDOWN;
        if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
        if (token) token->AddRef();
        tokens_.push_back(token);
        return S_OK;
    }

    // IMFMediaStream2: Frame Server starts and stops single streams through these.
    STDMETHODIMP SetStreamState(MF_STREAM_STATE s) override {
        if (s == MF_STREAM_STATE_RUNNING) return start(false);
        if (s == MF_STREAM_STATE_STOPPED) { stop(); return S_OK; }
        return MF_E_INVALID_STATE_TRANSITION;  // paused: a camera cannot pause
    }
    STDMETHODIMP GetStreamState(MF_STREAM_STATE *s) override { std::lock_guard<std::mutex> lk(lock_); *s = state_; return S_OK; }

    HRESULT start(bool post);  // post: queue MEStreamStarted (from the source's Start)
    void stop();
    void shutdown();

private:
    void run(int w, int rows, int fps, bool nv12);
    void dropTokens();  // with lock_ held

    std::atomic<ULONG> refs_{1};
    Source *src_;  // not counted, or the two would keep each other alive. The source ends with shutdown(), so with lock_ held and queue_ there it is there too
    IMFStreamDescriptor *sd_;
    IMFMediaEventQueue *queue_ = nullptr;
    std::recursive_mutex change_;  // one start or stop at a time, joining worker_ included; taken before lock_
    std::mutex lock_;
    MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
    std::deque<IUnknown *> tokens_;
    std::thread worker_;
    std::wstring camera_;  // cameraId, or empty: unknown
    std::atomic<bool> quit_{false};
};

class Source : public IMFMediaSourceEx, public IKsControl, public IMFGetService {
public:
    Source() {
        ++g_objects;
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
    }
    HRESULT init() {
        HRESULT hr = MFCreateEventQueue(&queue_);
        if (SUCCEEDED(hr)) hr = MFCreateAttributes(&attrs_, 4);
        std::vector<IMFMediaType *> types;
        for (const Mode &m : kModes)
            for (const GUID *g : {&MFVideoFormat_NV12, &MFVideoFormat_YUY2}) {
                IMFMediaType *t;
                if (SUCCEEDED(hr)) hr = makeType(m, *g, &t);
                if (SUCCEEDED(hr)) types.push_back(t);
            }
        IMFStreamDescriptor *sd = nullptr;
        if (SUCCEEDED(hr)) hr = MFCreateStreamDescriptor(0, (DWORD)types.size(), types.data(), &sd);
        IMFMediaTypeHandler *th = nullptr;
        if (SUCCEEDED(hr)) hr = sd->GetMediaTypeHandler(&th);
        if (SUCCEEDED(hr)) hr = th->SetCurrentMediaType(types[0]);
        if (th) th->Release();
        for (auto *t : types) t->Release();
        if (SUCCEEDED(hr)) {
            sd->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
            sd->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
            sd->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
            sd->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
            hr = MFCreatePresentationDescriptor(1, &sd, &pd_);
        }
        if (SUCCEEDED(hr)) hr = pd_->SelectStream(0);
        if (SUCCEEDED(hr)) stream_ = new Stream(this, sd);
        if (sd) sd->Release();
        return hr;
    }
    ~Source() {
        shutdownAll();
        if (stream_) stream_->Release();
        if (pd_) pd_->Release();
        if (attrs_) attrs_->Release();
        if (queue_) queue_->Release();
        MFShutdown();
        --g_objects;
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID iid, void **p) override {
        if (!p) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_IMFMediaEventGenerator || iid == IID_IMFMediaSource || iid == IID_IMFMediaSourceEx)
            *p = static_cast<IMFMediaSourceEx *>(this);
        else if (iid == __uuidof(IKsControl)) *p = static_cast<IKsControl *>(this);
        else if (iid == IID_IMFGetService) *p = static_cast<IMFGetService *>(this);
        else { *p = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { ULONG r = --refs_; if (!r) delete this; return r; }
    bool addRefUnlessLast() { ULONG r = refs_; while (r && !refs_.compare_exchange_weak(r, r + 1)); return r > 0; }  // false: it is being destroyed

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **e) override {
        IMFMediaEventQueue *q;
        { std::lock_guard<std::mutex> lk(lock_); if (shut_) return MF_E_SHUTDOWN; q = queue_; q->AddRef(); }
        HRESULT hr = q->GetEvent(flags, e);
        q->Release();
        return hr;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *st) override { std::lock_guard<std::mutex> lk(lock_); return shut_ ? MF_E_SHUTDOWN : queue_->BeginGetEvent(cb, st); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override { std::lock_guard<std::mutex> lk(lock_); return shut_ ? MF_E_SHUTDOWN : queue_->EndGetEvent(r, e); }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override { std::lock_guard<std::mutex> lk(lock_); return shut_ ? MF_E_SHUTDOWN : queue_->QueueEventParamVar(t, g, s, v); }

    // IMFMediaSource
    STDMETHODIMP GetCharacteristics(DWORD *c) override { std::lock_guard<std::mutex> lk(lock_); if (shut_) return MF_E_SHUTDOWN; *c = MFMEDIASOURCE_IS_LIVE; return S_OK; }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **pd) override { std::lock_guard<std::mutex> lk(lock_); return shut_ ? MF_E_SHUTDOWN : pd_->Clone(pd); }
    STDMETHODIMP Start(IMFPresentationDescriptor *pd, const GUID *timeFormat, const PROPVARIANT *pos) override {
        if (!pd) return E_INVALIDARG;
        if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        BOOL run = FALSE;
        {
            std::lock_guard<std::mutex> lk(lock_);
            if (shut_) return MF_E_SHUTDOWN;
            // The caller's presentation descriptor carries its stream selection and the media type it set.
            BOOL sel = FALSE;
            IMFStreamDescriptor *sd = nullptr;
            HRESULT hr = pd->GetStreamDescriptorByIndex(0, &sel, &sd);
            if (FAILED(hr)) return hr;
            sd->Release();
            run = sel;
        }
        HRESULT hr = S_OK;
        PROPVARIANT unk;
        PropVariantInit(&unk);
        unk.vt = VT_UNKNOWN;
        unk.punkVal = stream_;
        if (run) {
            hr = QueueEvent(started_ ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK, &unk);
            started_ = true;
            if (SUCCEEDED(hr)) hr = stream_->start(true);
        } else stream_->stop();
        PROPVARIANT t;
        PropVariantInit(&t);
        t.vt = VT_I8;
        t.hVal.QuadPart = pos && pos->vt == VT_I8 ? pos->hVal.QuadPart : MFGetSystemTime();
        QueueEvent(MESourceStarted, GUID_NULL, hr, &t);
        return hr;
    }
    STDMETHODIMP Stop() override {
        { std::lock_guard<std::mutex> lk(lock_); if (shut_) return MF_E_SHUTDOWN; }
        stream_->stop();
        return QueueEvent(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
    STDMETHODIMP Shutdown() override { shutdownAll(); return S_OK; }

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes **a) override { std::lock_guard<std::mutex> lk(lock_); if (shut_) return MF_E_SHUTDOWN; *a = attrs_; attrs_->AddRef(); return S_OK; }
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes **a) override {
        if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
        IMFStreamDescriptor *sd;
        HRESULT hr = stream_->GetStreamDescriptor(&sd);
        if (FAILED(hr)) return hr;
        hr = sd->QueryInterface(IID_PPV_ARGS(a));
        sd->Release();
        return hr;
    }
    STDMETHODIMP SetD3DManager(IUnknown *) override { return S_OK; }  // system-memory frames only

    // IKsControl: no camera controls through this path yet.
    STDMETHODIMP_(NTSTATUS) KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP_(NTSTATUS) KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP_(NTSTATUS) KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID *p) override { if (p) *p = nullptr; return MF_E_UNSUPPORTED_SERVICE; }

    std::wstring camera() const {  // the camera this source was made for: Frame Server puts its link in the attributes before starting
        WCHAR *link = nullptr;
        UINT32 len;
        if (FAILED(attrs_->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &len))) return L"";
        const std::wstring id = ps3eye::cameraId(link);
        CoTaskMemFree(link);
        return id;
    }

private:
    void shutdownAll() {
        {
            std::lock_guard<std::mutex> lk(lock_);
            if (shut_) return;
            shut_ = true;
        }
        if (stream_) stream_->shutdown();
        if (queue_) queue_->Shutdown();
    }

    std::atomic<ULONG> refs_{1};
    std::mutex lock_;
    bool shut_ = false, started_ = false;
    IMFMediaEventQueue *queue_ = nullptr;
    IMFAttributes *attrs_ = nullptr;
    IMFPresentationDescriptor *pd_ = nullptr;
    Stream *stream_ = nullptr;
};

Stream::Stream(Source *src, IMFStreamDescriptor *sd) : src_(src), sd_(sd) {
    sd_->AddRef();
    MFCreateEventQueue(&queue_);
}
Stream::~Stream() {
    shutdown();
    sd_->Release();
}

STDMETHODIMP Stream::GetMediaSource(IMFMediaSource **s) {
    if (!s) return E_POINTER;
    std::lock_guard<std::mutex> lk(lock_);
    if (!queue_ || !src_->addRefUnlessLast()) return MF_E_SHUTDOWN;
    *s = static_cast<IMFMediaSourceEx *>(src_);
    return S_OK;
}

HRESULT Stream::start(bool post) {
    std::lock_guard<std::recursive_mutex> one(change_);
    IMFMediaTypeHandler *th;
    IMFMediaType *t = nullptr;
    HRESULT hr = sd_->GetMediaTypeHandler(&th);
    if (SUCCEEDED(hr)) { hr = th->GetCurrentMediaType(&t); th->Release(); }
    if (FAILED(hr)) return hr;
    UINT32 w = 0, h = 0, num = 0, den = 1;
    GUID sub = GUID_NULL;
    MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &num, &den);
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    t->Release();
    stop();  // a restart (new media type) closes the camera first
    {
        std::lock_guard<std::mutex> lk(lock_);
        if (!queue_) return MF_E_SHUTDOWN;
        state_ = MF_STREAM_STATE_RUNNING;
        quit_ = false;
        camera_ = src_->camera();
        worker_ = std::thread(&Stream::run, this, (int)w, (int)h, den ? (int)((num + den / 2) / den) : 60, sub == MFVideoFormat_NV12);
    }
    if (post) {
        PROPVARIANT v;
        PropVariantInit(&v);
        v.vt = VT_I8;
        v.hVal.QuadPart = MFGetSystemTime();
        QueueEvent(MEStreamStarted, GUID_NULL, S_OK, &v);
    }
    return S_OK;
}

void Stream::stop() {
    std::lock_guard<std::recursive_mutex> one(change_);
    bool was;
    {
        std::lock_guard<std::mutex> lk(lock_);
        was = state_ == MF_STREAM_STATE_RUNNING;
        state_ = MF_STREAM_STATE_STOPPED;
        quit_ = true;
        dropTokens();
    }
    if (worker_.joinable()) worker_.join();
    if (was) QueueEvent(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

void Stream::shutdown() {
    std::lock_guard<std::recursive_mutex> one(change_);  // until the queue is gone, or a start that waited would begin after stop()
    stop();
    std::lock_guard<std::mutex> lk(lock_);
    if (queue_) { queue_->Shutdown(); queue_->Release(); queue_ = nullptr; }
}

void Stream::dropTokens() {
    for (auto *t : tokens_) if (t) t->Release();
    tokens_.clear();
}

// Owns the camera while the stream runs: the DirectShow filter's loop (filter.cpp), delivering to MF instead.
void Stream::run(int w, int rows, int fps, bool nv12) {  // rows: of the picture; 360 and 400 are the middle of 480
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    const int h = w * 3 / 4;
    const ps3eye::Format fmt = nv12 ? ps3eye::Format::I420 : ps3eye::Format::YUY2;  // NV12: I420 with its chroma interleaved
    const DWORD bytes = (DWORD)ps3eye::frameBytes(fmt, w, rows);
    ps3eye::Camera cam;
    ps3eye::Processor proc;
    ps3eye::FrameTasks tasks(true);  // automatic exposure / white balance, shading calibration, settings window frames
    ps3eye::SettingsWatch watch;
    std::vector<uint8_t> chroma(nv12 ? w * rows / 2 : 0);
    auto apply = [&] {
        const ps3eye::Settings s = ps3eye::loadSettings(cam.camera());
        cam.setSettings(s);
        proc.set(s);
        proc.setLight(ps3eye::AutoControl::bandPeriod(s, w, cam.fps()), w == 320 ? 278 : 510, cam.fps());
        uint16_t map[ps3eye::kShadeN];
        proc.setShading(ps3eye::loadShading(map, cam.camera()) ? map : nullptr);
        tasks.settingsChanged(cam.camera());
    };
    auto open = [&] {
        // The camera this source was made for; if Windows didn't say, the one picked in the settings app.
        const auto devs = ps3eye::camerasInOrder();
        const auto own = std::find_if(devs.begin(), devs.end(), [&](const std::wstring &p) { return ps3eye::cameraId(p) == camera_; });
        if (devs.empty() || (own == devs.end() && !camera_.empty()) || !cam.open(own == devs.end() ? devs[0] : *own)) return false;
        cam.recognise();
        cam.setSettings(ps3eye::loadSettings(cam.camera()));
        tasks.begin(&cam, proc, cam.camera(), w, fps);
        if (!cam.start(w, fps)) { cam.close(); return false; }
        apply();
        return true;
    };
    proc.configure(w, h);
    proc.showRows(rows);
    bool ok = false;
    for (int i = 0; i < 20 && !quit_ && !(ok = open()); i++) Sleep(100);  // WinUSB allows one handle; another app may be letting go
    if (!ok && !quit_) QueueEvent(MEError, GUID_NULL, MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED, nullptr);
    LARGE_INTEGER qf;
    QueryPerformanceFrequency(&qf);
    bool first = true;
    ULONGLONG nextTry = 0;
    while (ok && !quit_) {
        if (WaitForSingleObject(watch.event(), 0) == WAIT_OBJECT_0) {
            watch.rearm();
            apply();
        }
        uint64_t id;
        const uint8_t *bayer = cam.beginFrame(&id, 50);
        if (!bayer) {
            if (cam.dead() || !cam.isOpen()) {  // unplugged: retry twice a second
                if (GetTickCount64() >= nextTry) {
                    nextTry = GetTickCount64() + 500;
                    cam.close();
                    if (open()) first = true;
                } else Sleep(50);
            }
            continue;
        }
        IMFMediaBuffer *buf = nullptr;
        BYTE *p = nullptr;
        int64_t qpc = 0;
        int r = 0;
        // Processed row by row while the frame arrives, so it is ready just after its last row. The app often asks for a
        // frame when it has already begun (the last one was handed over later than the short pause between frames), so
        // that is looked for all along. If nobody asks, only automatic exposure looks at the frame.
        while (r < h && (r = cam.waitRows(id, r + 1, &qpc, 100)) >= 0) {
            if (!buf) {
                { std::lock_guard<std::mutex> lk(lock_); if (tokens_.empty()) continue; }
                if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) { buf = nullptr; continue; }
                if (FAILED(buf->Lock(&p, nullptr, nullptr))) { buf->Release(); buf = nullptr; continue; }
                {
                    const ps3eye::Camera::Live now = cam.live();
                    proc.setLift(now.total()), proc.setExposure(now.lines, now.turn, now.light, now.own, now.redTimes, now.blueTimes, now.asked());
                }
                proc.begin(fmt, p, false, id);
            }
            proc.rows(bayer, r);
            if (proc.shown()) break;  // 16:9: before the last row
        }
        // What the picture doesn't need comes after it was handed over. The camera keeps lending the frame until the next beginFrame.
        auto rest = [&] {
            while (r >= 0 && r < h && (r = cam.waitRows(id, r + 1, nullptr, 100)) >= 0) proc.rows(bayer, r);  // for the noise filter
            if (r == h) tasks.frame(bayer, w, h, cam.fps(), &cam);
        };
        if (!buf) { rest(); continue; }
        const bool done = r >= 0 && proc.shown() && !proc.half();
        if (!qpc) { LARGE_INTEGER q; QueryPerformanceCounter(&q); qpc = q.QuadPart; }
        if (done && nv12) {  // I420 U plane then V plane -> NV12 UV pairs
            const int n = w * rows / 4;
            memcpy(chroma.data(), p + w * rows, n * 2);
            uint8_t *uv = p + w * rows;
            for (int i = 0; i < n; i++) uv[2 * i] = chroma[i], uv[2 * i + 1] = chroma[n + i];
        }
        buf->Unlock();
        IMFSample *smp = nullptr;
        if (done) buf->SetCurrentLength(bytes);
        if (done && SUCCEEDED(MFCreateSample(&smp))) {
            smp->AddBuffer(buf);
            // QPC time (MFGetSystemTime's clock) when the frame's last USB transfer completed.
            smp->SetSampleTime((LONGLONG)(qpc / (double)qf.QuadPart * 1e7));
            smp->SetSampleDuration(10000000LL / cam.fps());
            smp->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            if (first) smp->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
            first = false;
            IUnknown *token = nullptr;
            bool deliver = false;
            {
                std::lock_guard<std::mutex> lk(lock_);
                if (!tokens_.empty() && state_ == MF_STREAM_STATE_RUNNING) { token = tokens_.front(); tokens_.pop_front(); deliver = true; }
            }
            if (deliver) {
                if (token) { smp->SetUnknown(MFSampleExtension_Token, token); token->Release(); }
                PROPVARIANT v;
                PropVariantInit(&v);
                v.vt = VT_UNKNOWN;
                v.punkVal = smp;
                QueueEvent(MEMediaSample, GUID_NULL, S_OK, &v);
            }
            smp->Release();
        }
        buf->Release();
        rest();
    }
    tasks.end(proc);
    cam.close();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

class Factory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void **p) override {
        if (!p) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_IClassFactory) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }  // static object
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown *outer, REFIID iid, void **p) override {
        if (!p) return E_POINTER;
        *p = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        Source *s = new (std::nothrow) Source();
        if (!s) return E_OUTOFMEMORY;
        HRESULT hr = s->init();
        if (SUCCEEDED(hr)) hr = s->QueryInterface(iid, p);
        s->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override { lock ? ++g_locks : --g_locks; return S_OK; }
};
static Factory g_factory;

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **p) {
    if (clsid != CLSID_PS3EyeMediaSource) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(iid, p);
}
STDAPI DllCanUnloadNow() { return g_objects == 0 && g_locks == 0 ? S_OK : S_FALSE; }

BOOL APIENTRY DllMain(HMODULE m, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_module = m; DisableThreadLibraryCalls(m); }
    return TRUE;
}
