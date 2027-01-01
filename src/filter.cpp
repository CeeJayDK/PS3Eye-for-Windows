// DirectShow video capture source for the PS3 Eye, registered under "Video Capture Sources"
// so DirectShow apps (Chromium/Edge, Firefox, OBS, ...) list it. Built on Microsoft's
// DirectShow BaseClasses (third_party). Output: RGB24 (bottom-up DIBs), YUY2 or I420.
#include <streams.h>
#include <initguid.h>
#include <ks.h>
#include <ksmedia.h>
#include <vidcap.h>
#include <math.h>
#include <avrt.h>
#include <algorithm>
#include <memory>
#include "ps3eye.h"
#include "image.h"
#include "tasks.h"
#include "ui.h"
#include "names.h"
#include "modes.h"

// One camera per CLSID, as ps3eye::entryClass: {6E2A4C61-7F3B-4E0B-9B52-3D0C2E5A9E01}, {6E2A4C65-...}, {6E2A4C80-...} and so on
DEFINE_GUID(CLSID_PS3EyeCamera, 0x6e2a4c61, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
template <int N> const CLSID kCamera = {N > 2 ? 0x6e2a4c80ul + N - 3 : N > 1 ? 0x6e2a4c65ul : 0x6e2a4c61ul, 0x7f3b, 0x4e0b, {0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01}};

static const int kNumModes = sizeof kModes / sizeof kModes[0];

// Each mode in each format: RGB24 first (what older apps take by default); Chromium prefers I420.
using ps3eye::Format;
static const Format kFormats[] = {Format::RGB24, Format::YUY2, Format::I420};
static const int kNumTypes = kNumModes * 3;
DEFINE_GUID(SUBTYPE_I420, 0x30323449, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
static const GUID *const kSubtypes[] = {&MEDIASUBTYPE_RGB24, &MEDIASUBTYPE_YUY2, &SUBTYPE_I420};
static const DWORD kCompression[] = {BI_RGB, MAKEFOURCC('Y', 'U', 'Y', '2'), MAKEFOURCC('I', '4', '2', '0')};
static const WORD kBits[] = {24, 16, 12};

static void makeType(CMediaType *mt, int i) {
    const Mode &m = kModes[i / 3];
    int f = i % 3, w = m.w, h = m.h, size = ps3eye::frameBytes(kFormats[f], w, h);
    auto *vih = (VIDEOINFOHEADER *)mt->AllocFormatBuffer(sizeof(VIDEOINFOHEADER));
    ZeroMemory(vih, sizeof *vih);
    vih->AvgTimePerFrame = 10000000 / m.fps;
    vih->dwBitRate = (DWORD)((LONGLONG)size * 8 * m.fps);
    vih->bmiHeader = {sizeof(BITMAPINFOHEADER), w, h, 1, kBits[f], kCompression[f], (DWORD)size};
    mt->SetType(&MEDIATYPE_Video);
    mt->SetSubtype(kSubtypes[f]);
    mt->SetFormatType(&FORMAT_VideoInfo);
    mt->SetTemporalCompression(FALSE);
    mt->SetSampleSize(size);
}

// Camera, picture processing and control state shared by the filter (controls) and its pin.
struct Shared {
    int entry = 1;  // of the DirectShow list (entryFor)
    std::mutex lock;  // open/close/start
    ps3eye::Camera cam;
    ps3eye::Processor proc;
    std::atomic<bool> streaming{false};
    std::atomic<int> width{640}, fps{60};  // current or last mode, for the exposure-time conversion
    int lines() const { return width == 320 ? 278 : 510; }  // a frame's, in sensor lines
    double linesPerSecond() const { return lines() * ps3eye::Camera::exactRate(width, fps); }
    // Whose settings these are: the camera opened last, or the one this entry is for.
    std::wstring camera() {
        std::lock_guard<std::mutex> lk(whoLock);
        return who.empty() ? ps3eye::cameraNumbered(entry) : who;
    }
    void opened(const std::wstring &camera) { std::lock_guard<std::mutex> lk(whoLock); who = camera; }
private:
    std::mutex whoLock;
    std::wstring who;
};

class EyePin : public CSourceStream, public IAMStreamConfig, public IKsPropertySet {
public:
    EyePin(HRESULT *hr, CSource *f, Shared &sh) : CSourceStream(L"Capture", hr, f, L"Capture"), sh_(sh) {
        makeType(&m_mt, 0);
    }
    DECLARE_IUNKNOWN
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IAMStreamConfig) return GetInterface((IAMStreamConfig *)this, ppv);
        if (riid == IID_IKsPropertySet) return GetInterface((IKsPropertySet *)this, ppv);
        return CSourceStream::NonDelegatingQueryInterface(riid, ppv);
    }

    // Media types: after IAMStreamConfig::SetFormat only that one is offered.
    HRESULT GetMediaType(int i, CMediaType *mt) override {
        CAutoLock lk(m_pFilter->pStateLock());
        if (fixed_) { if (i != 0) return VFW_S_NO_MORE_ITEMS; *mt = m_mt; return S_OK; }
        if (i < 0) return E_INVALIDARG;
        if (i >= kNumTypes) return VFW_S_NO_MORE_ITEMS;
        makeType(mt, i);
        return S_OK;
    }
    static int formatOf(const CMediaType *mt) {  // index into kFormats, or -1
        if (*mt->Type() != MEDIATYPE_Video || *mt->FormatType() != FORMAT_VideoInfo || mt->FormatLength() < sizeof(VIDEOINFOHEADER))
            return -1;
        auto *v = (VIDEOINFOHEADER *)mt->Format();
        int w = v->bmiHeader.biWidth, h = v->bmiHeader.biHeight;
        if (std::none_of(std::begin(kModes), std::end(kModes), [&](const Mode &m) { return m.w == w && m.h == abs(h); })) return -1;
        for (int f = 0; f < 3; f++)
            if (*mt->Subtype() == *kSubtypes[f] && v->bmiHeader.biCompression == kCompression[f] &&
                v->bmiHeader.biBitCount == kBits[f] && (f == 0 || h > 0))  // YUV is always top-down
                return f;
        return -1;
    }
    HRESULT CheckMediaType(const CMediaType *mt) override { return formatOf(mt) < 0 ? E_INVALIDARG : S_OK; }
    HRESULT DecideBufferSize(IMemAllocator *a, ALLOCATOR_PROPERTIES *req) override {
        auto *v = (VIDEOINFOHEADER *)m_mt.Format();
        req->cBuffers = (std::max)(req->cBuffers, 3L);
        req->cbBuffer = (std::max)(req->cbBuffer, (long)ps3eye::frameBytes(kFormats[formatOf(&m_mt)], v->bmiHeader.biWidth, abs(v->bmiHeader.biHeight)));
        ALLOCATOR_PROPERTIES got;
        HRESULT hr = a->SetProperties(req, &got);
        if (FAILED(hr)) return hr;
        return got.cbBuffer < req->cbBuffer ? E_FAIL : S_OK;
    }

    // Streaming: the worker thread owns the camera between pause/run and stop.
    HRESULT OnThreadCreate() override {
        auto *v = (VIDEOINFOHEADER *)m_mt.Format();
        columns_ = v->bmiHeader.biWidth, w_ = columns_ == ps3eye::Camera::kNarrow ? 640 : columns_;
        const int rows = abs(v->bmiHeader.biHeight);  // shown
        h_ = w_ * 3 / 4;
        bottomUp_ = v->bmiHeader.biHeight > 0;
        format_ = kFormats[formatOf(&m_mt)];
        bytes_ = ps3eye::frameBytes(format_, columns_, rows);
        fps_ = v->AvgTimePerFrame > 0 ? (int)((10000000 + v->AvgTimePerFrame / 2) / v->AvgTimePerFrame) : 60;
        DWORD task = 0;
        mmcss_ = AvSetMmThreadCharacteristicsW(L"Capture", &task);
        watch_ = std::make_unique<ps3eye::SettingsWatch>();
        sh_.proc.configure(w_, h_);
        sh_.proc.showRows(rows), sh_.proc.showColumns(columns_);
        // WinUSB allows one open handle; an app reopening the camera may still be releasing it.
        for (int i = 0; !openCamera(); i++) {
            if (i == 20) { OnThreadDestroy(); return VFW_E_NO_CAPTURE_HARDWARE; }
            Sleep(100);
        }
        first_ = true;
        QueryPerformanceFrequency(&qpf_);
        return S_OK;
    }
    HRESULT OnThreadDestroy() override {
        {
            std::lock_guard<std::mutex> lk(sh_.lock);
            sh_.streaming = false;
            tasks_.end(sh_.proc);
            sh_.cam.close();
        }
        watch_.reset();
        if (mmcss_) AvRevertMmThreadCharacteristics(mmcss_);
        mmcss_ = nullptr;
        return S_OK;
    }
    HRESULT FillBuffer(IMediaSample *) override { return E_UNEXPECTED; }  // unused: see loop below

    void setLight(const ps3eye::Settings &s) {  // the light bands to remove, for this mode
        sh_.proc.setLight(ps3eye::AutoControl::bandPeriod(s, columns_, sh_.fps), w_ == 320 ? 278 : 510, sh_.fps);
    }

    void loadSettings() {  // of the camera that is open
        const std::wstring camera = sh_.camera();
        const ps3eye::Settings s = ps3eye::loadSettings(camera);
        sh_.cam.setSettings(s);
        sh_.proc.set(s);
        setLight(s);
        uint16_t map[ps3eye::kShadeN];
        sh_.proc.setShading(ps3eye::loadShading(map, camera) ? map : nullptr);
        tasks_.settingsChanged(camera);
    }

    // The camera of this filter's entry, and no other: a program that asks for camera 1 must not show what camera 2 sees.
    bool openCamera() {
        const std::wstring path = ps3eye::cameraFor(sh_.entry);
        std::lock_guard<std::mutex> lk(sh_.lock);
        if (path.empty() || !sh_.cam.open(path)) return false;
        sh_.cam.recognise();
        sh_.opened(sh_.cam.camera());
        loadSettings();
        tasks_.begin(&sh_.cam, sh_.proc, sh_.camera(), columns_, fps_);
        if (!sh_.cam.start(columns_, fps_)) { sh_.cam.close(); return false; }
        sh_.width = w_, sh_.fps = sh_.cam.fps();
        frameTime_ = 10000000 / sh_.fps;
        setLight(ps3eye::loadSettings(sh_.camera()));  // the rate may be another than asked for
        sh_.streaming = true;
        return true;
    }

    // Own loop so the thread waits for camera frames while still answering stop/pause.
    HRESULT DoBufferProcessingLoop() override {
        Command com;
        OnThreadStartPlay();
        ULONGLONG nextTry = 0;
        do {
            while (!CheckRequest(&com)) {
                if (WaitForSingleObject(watch_->event(), 0) == WAIT_OBJECT_0) {  // settings changed
                    watch_->rearm();
                    loadSettings();
                }
                uint64_t id;
                const uint8_t *bayer = sh_.cam.beginFrame(&id, 50);
                if (!bayer) {
                    if (sh_.cam.dead() || !sh_.cam.isOpen()) {  // unplugged: retry twice a second
                        if (GetTickCount64() >= nextTry) {
                            nextTry = GetTickCount64() + 500;
                            { std::lock_guard<std::mutex> lk(sh_.lock); sh_.streaming = false; sh_.cam.close(); }
                            if (openCamera()) first_ = true;
                        } else {
                            Sleep(50);
                        }
                    }
                    continue;
                }
                IMediaSample *s;
                if (FAILED(GetDeliveryBuffer(&s, nullptr, nullptr, 0))) { Sleep(1); continue; }
                BYTE *p;
                if (FAILED(s->GetPointer(&p)) || s->GetSize() < bytes_) { s->Release(); continue; }
                // Process rows while the frame arrives, so it is ready just after its last row.
                ps3eye::follow(sh_.proc, sh_.cam.live());
                sh_.proc.begin(format_, p, bottomUp_, id);
                int64_t qpc = 0;
                int r = 0;
                while (!sh_.proc.shown() && (r = sh_.cam.waitRows(id, r + 1, &qpc, 100)) >= 0) sh_.proc.rows(bayer, r);
                if (r < 0) { s->Release(); continue; }  // dropped by the camera, or it stalled
                auto rest = [&] {
                    while (r >= 0 && r < h_ && (r = sh_.cam.waitRows(id, r + 1, nullptr, 100)) >= 0) sh_.proc.rows(bayer, r);  // for the noise filter
                    if (r == h_) tasks_.frame(bayer, w_, h_, sh_.fps, &sh_.cam);  // the camera keeps lending this frame until the next beginFrame
                };
                if (sh_.proc.half()) { s->Release(); rest(); continue; }
                if (!qpc) { LARGE_INTEGER q; QueryPerformanceCounter(&q); qpc = q.QuadPart; }  // 16:9: rows are still to come
                s->SetActualDataLength(bytes_);
                s->SetSyncPoint(TRUE);
                s->SetDiscontinuity(first_);
                first_ = false;
                // Stream time when the frame's last USB transfer (that the picture needs) completed.
                // Before the graph runs there is no stream time: that picture would come out as due when the PC's uptime has passed
                // once more, and a renderer that keeps to the times (Windows' own do) waits for it.
                CRefTime now;
                FILTER_STATE state;
                if (SUCCEEDED(m_pFilter->GetState(0, &state)) && state == State_Running && SUCCEEDED(m_pFilter->StreamTime(now))) {
                    LARGE_INTEGER q;
                    QueryPerformanceCounter(&q);
                    // 2 ms later than that: the finished picture is here 0.5 ms after its last row, and Windows' VMR-9 leaves out most that are late.
                    REFERENCE_TIME start = now.m_time - (q.QuadPart - qpc) * 10000000 / qpf_.QuadPart + 20000;
                    REFERENCE_TIME end = start + frameTime_;
                    s->SetTime(&start, &end);
                } else {
                    s->SetTime(nullptr, nullptr);
                }
                HRESULT hr = Deliver(s);
                s->Release();
                rest();
                if (hr != S_OK) return S_OK;  // downstream refused; wait for the next command
            }
            if (com == CMD_RUN || com == CMD_PAUSE) Reply(NOERROR);
            else if (com != CMD_STOP) Reply((DWORD)E_UNEXPECTED);
        } while (com != CMD_STOP);
        return S_FALSE;
    }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE *pmt) override {
        CAutoLock lk(m_pFilter->pStateLock());
        if (!pmt) return E_POINTER;
        if (m_pFilter->IsActive()) return VFW_E_WRONG_STATE;
        CMediaType mt(*pmt);
        if (FAILED(CheckMediaType(&mt))) return VFW_E_INVALIDMEDIATYPE;
        m_mt = mt;
        fixed_ = true;
        if (IsConnected()) {
            IFilterGraph *g = m_pFilter->GetFilterGraph();
            if (g) g->Reconnect(this);
        }
        return S_OK;
    }
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE **pp) override {
        CAutoLock lk(m_pFilter->pStateLock());
        if (!pp) return E_POINTER;
        *pp = CreateMediaType(&m_mt);
        return *pp ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetNumberOfCapabilities(int *count, int *size) override {
        if (!count || !size) return E_POINTER;
        *count = kNumTypes;
        *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }
    STDMETHODIMP GetStreamCaps(int i, AM_MEDIA_TYPE **pp, BYTE *caps) override {
        if (i < 0 || i >= kNumTypes) return S_FALSE;
        if (!pp || !caps) return E_POINTER;
        CMediaType mt;
        makeType(&mt, i);
        *pp = CreateMediaType(&mt);
        if (!*pp) return E_OUTOFMEMORY;
        auto *c = (VIDEO_STREAM_CONFIG_CAPS *)caps;
        ZeroMemory(c, sizeof *c);
        const Mode &m = kModes[i / 3];
        SIZE sz = {m.w, m.h};
        c->guid = FORMAT_VideoInfo;
        c->InputSize = c->MinCroppingSize = c->MaxCroppingSize = c->MinOutputSize = c->MaxOutputSize = sz;
        c->MinFrameInterval = c->MaxFrameInterval = 10000000 / m.fps;
        c->MinBitsPerSecond = c->MaxBitsPerSecond = ((VIDEOINFOHEADER *)mt.Format())->dwBitRate;
        return S_OK;
    }

    // IKsPropertySet: says this is a capture pin (Chromium looks the pin up this way).
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD cb, DWORD *ret) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (ret) *ret = sizeof(GUID);
        if (!data) return ret ? S_OK : E_POINTER;
        if (cb < sizeof(GUID)) return E_UNEXPECTED;
        *(GUID *)data = PIN_CATEGORY_CAPTURE;
        return S_OK;
    }
    STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD *support) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (support) *support = KSPROPERTY_SUPPORT_GET;
        return S_OK;
    }

private:
    Shared &sh_;
    std::unique_ptr<ps3eye::SettingsWatch> watch_;
    ps3eye::FrameTasks tasks_{true};  // shading calibration, frames for the settings window
    HANDLE mmcss_ = nullptr;
    Format format_ = Format::RGB24;
    int w_ = 640, h_ = 480, fps_ = 60, bytes_ = 0, columns_ = 640;  // columns_: shown
    bool bottomUp_ = true, fixed_ = false, first_ = true;
    REFERENCE_TIME frameTime_ = 0;
    LARGE_INTEGER qpf_ = {};
};

// Camera controls as a KS control node, the way UVC cameras expose them: Chromium (and other
// apps) get ICameraControl and IVideoProcAmp through IKsTopologyInfo::CreateNodeInstance.
// They read and write the camera's settings (registry); a streaming filter applies changes live.
// Exposure is in log2 seconds; the sensor's exposure register is about value/255 of a frame.
#define NI2(N) \
    STDMETHODIMP get_##N(long *, long *) override { return E_NOTIMPL; } \
    STDMETHODIMP put_##N(long, long) override { return E_NOTIMPL; }
#define NI_RANGE(N) \
    STDMETHODIMP getRange_##N(long *, long *, long *, long *, long *) override { return E_NOTIMPL; }
#define NI3(N) NI2(N) NI_RANGE(N)
#define AMP(N, field) \
    STDMETHODIMP get_##N(long *v, long *f) override { return getv(&ps3eye::Settings::field, v, f); } \
    STDMETHODIMP put_##N(long v, long) override { return putv(&ps3eye::Settings::field, v); } \
    STDMETHODIMP getRange_##N(long *a, long *b, long *c, long *d, long *e) override { return range(&ps3eye::Settings::field, a, b, c, d, e); }

class Controls : public ICameraControl, public IVideoProcAmp {
public:
    Controls(Shared &sh, IUnknown *owner) : sh_(sh), owner_(owner) { owner_->AddRef(); }  // keeps sh_ alive
    virtual ~Controls() { owner_->Release(); }
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(ICameraControl)) *ppv = (ICameraControl *)this;
        else if (riid == __uuidof(IVideoProcAmp)) *ppv = (IVideoProcAmp *)this;
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }

    // ICameraControl: exposure only.
    STDMETHODIMP get_Exposure(long *v, long *f) override {
        if (!v || !f) return E_POINTER;
        ps3eye::Settings s = ps3eye::loadSettings(sh_.camera());
        *v = lround(log2((std::min)((std::max)(s.exposure, 1), sh_.lines() - 2) / sh_.linesPerSecond()));
        *f = s.autoExposure ? CameraControl_Flags_Auto : CameraControl_Flags_Manual;
        return S_OK;
    }
    STDMETHODIMP put_Exposure(long v, long f) override {
        ps3eye::Settings s = ps3eye::loadSettings(sh_.camera());
        if (f & CameraControl_Flags_Auto) {
            s.autoExposure = 1;
        } else {
            if (s.autoExposure && sh_.streaming) s.gain = sh_.cam.live().gain, s.lift = (int)lround(sh_.cam.live().lift * 100);  // keep the gain automatic found
            v = (std::min)((std::max)(v, minExp()), maxExp());
            s.autoExposure = 0;
            s.exposure = (std::min)((std::max)((int)lround(exp2(v) * sh_.linesPerSecond()), 1), sh_.lines() - 2);
        }
        ps3eye::saveSettings(s, sh_.camera());
        return S_OK;
    }
    STDMETHODIMP getRange_Exposure(long *mn, long *mx, long *step, long *def, long *caps) override {
        if (!mn || !mx || !step || !def || !caps) return E_POINTER;
        *mn = minExp();
        *mx = *def = maxExp();
        *step = 1;
        *caps = CameraControl_Flags_Auto | CameraControl_Flags_Manual;
        return S_OK;
    }
    NI3(Focus) NI3(Iris) NI3(Zoom) NI3(Pan) NI3(Tilt) NI3(Roll)
    NI3(ExposureRelative) NI3(FocusRelative) NI3(IrisRelative) NI3(ZoomRelative) NI3(TiltRelative) NI3(RollRelative)
    NI2(PanRelative) NI_RANGE(PanRelative) NI2(ScanMode) NI2(PrivacyMode)
    STDMETHODIMP get_FocalLengths(long *, long *, long *) override { return E_NOTIMPL; }
    STDMETHODIMP get_PanTilt(long *, long *, long *) override { return E_NOTIMPL; }
    STDMETHODIMP put_PanTilt(long, long, long) override { return E_NOTIMPL; }
    STDMETHODIMP get_PanTiltRelative(long *, long *, long *) override { return E_NOTIMPL; }
    STDMETHODIMP put_PanTiltRelative(long, long, long) override { return E_NOTIMPL; }

    // IVideoProcAmp: gain is the sensor's (with manual exposure); the rest is done in software.
    AMP(Brightness, brightness) AMP(Contrast, contrast) AMP(Gamma, gamma) AMP(Saturation, saturation)
    AMP(Hue, hue) AMP(Gain, gain)
    NI3(BacklightCompensation) NI3(ColorEnable) NI3(Sharpness) NI3(WhiteBalance)
    NI3(DigitalMultiplier) NI3(PowerlineFrequency)
    STDMETHODIMP get_WhiteBalanceComponent(long *, long *, long *) override { return E_NOTIMPL; }
    STDMETHODIMP put_WhiteBalanceComponent(long, long, long) override { return E_NOTIMPL; }
    NI_RANGE(WhiteBalanceComponent)

private:
    long minExp() { return (long)ceil(log2(2 / sh_.linesPerSecond())); }
    long maxExp() { return (long)floor(log2(sh_.lines() / sh_.linesPerSecond())); }
    static const ps3eye::Field *field(int ps3eye::Settings::*p) {
        for (int i = 0; i < ps3eye::kNumFields; i++)
            if (ps3eye::kFields[i].p == p) return &ps3eye::kFields[i];
        return nullptr;
    }
    HRESULT getv(int ps3eye::Settings::*p, long *v, long *f) {
        if (!v || !f) return E_POINTER;
        *v = ps3eye::loadSettings(sh_.camera()).*p;
        *f = VideoProcAmp_Flags_Manual;
        return S_OK;
    }
    HRESULT putv(int ps3eye::Settings::*p, long v) {
        const ps3eye::Field *fd = field(p);
        ps3eye::Settings s = ps3eye::loadSettings(sh_.camera());
        s.*p = (int)(std::min)((std::max)(v, (long)fd->min), (long)fd->max);
        ps3eye::linkTone(s, p);
        ps3eye::saveSettings(s, sh_.camera());
        return S_OK;
    }
    HRESULT range(int ps3eye::Settings::*p, long *mn, long *mx, long *step, long *d, long *caps) {
        if (!mn || !mx || !step || !d || !caps) return E_POINTER;
        const ps3eye::Field *fd = field(p);
        *mn = fd->min, *mx = fd->max, *step = 1, *d = ps3eye::Settings().*p, *caps = VideoProcAmp_Flags_Manual;
        return S_OK;
    }
    Shared &sh_;
    IUnknown *owner_;
    LONG ref_ = 0;
};

class EyeFilter : public CSource, public IKsTopologyInfo, public ISpecifyPropertyPages, public IPS3EyeWhich {
public:
    template <int entry> static CUnknown *WINAPI Create(LPUNKNOWN outer, HRESULT *hr) {
        auto *f = new EyeFilter(outer, hr, entry, kCamera<entry>);
        if (FAILED(*hr)) { delete f; return nullptr; }
        return f;
    }
    DECLARE_IUNKNOWN
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void **ppv) override {
        if (riid == __uuidof(IKsTopologyInfo)) return GetInterface((IKsTopologyInfo *)this, ppv);
        if (riid == IID_ISpecifyPropertyPages) return GetInterface((ISpecifyPropertyPages *)this, ppv);
        if (riid == IID_IPS3EyeWhich) return GetInterface((IPS3EyeWhich *)this, ppv);
        return CSource::NonDelegatingQueryInterface(riid, ppv);
    }

    // IKsTopologyInfo: node 0 camera terminal, node 1 processing unit, as on a UVC camera.
    STDMETHODIMP get_NumCategories(DWORD *n) override { if (!n) return E_POINTER; *n = 1; return S_OK; }
    STDMETHODIMP get_Category(DWORD i, GUID *g) override {
        if (!g) return E_POINTER;
        if (i != 0) return E_INVALIDARG;
        *g = KSCATEGORY_CAPTURE;
        return S_OK;
    }
    STDMETHODIMP get_NumConnections(DWORD *n) override { if (!n) return E_POINTER; *n = 0; return S_OK; }
    STDMETHODIMP get_ConnectionInfo(DWORD, KSTOPOLOGY_CONNECTION *) override { return E_INVALIDARG; }
    STDMETHODIMP get_NumNodes(DWORD *n) override { if (!n) return E_POINTER; *n = 2; return S_OK; }
    STDMETHODIMP get_NodeType(DWORD id, GUID *g) override {
        if (!g) return E_POINTER;
        if (id > 1) return E_INVALIDARG;
        *g = id == 0 ? KSNODETYPE_VIDEO_CAMERA_TERMINAL : KSNODETYPE_VIDEO_PROCESSING;
        return S_OK;
    }
    STDMETHODIMP get_NodeName(DWORD id, WCHAR *buf, DWORD size, DWORD *len) override {
        if (id > 1) return E_INVALIDARG;
        const wchar_t *name = id == 0 ? L"Camera" : L"Processing";
        DWORD need = (DWORD)(wcslen(name) + 1) * sizeof(WCHAR);
        if (len) *len = need;
        if (!buf) return len ? S_OK : E_POINTER;
        if (size < need) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        memcpy(buf, name, need);
        return S_OK;
    }
    STDMETHODIMP CreateNodeInstance(DWORD id, REFIID iid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (id > 1) return E_INVALIDARG;
        auto *c = new Controls(sh_, GetOwner());
        c->AddRef();
        HRESULT hr = c->QueryInterface(iid, ppv);
        c->Release();
        return hr;
    }

    // ISpecifyPropertyPages: the settings page (OBS "Configure Video", GraphEdit, ...).
    STDMETHODIMP GetPages(CAUUID *pages) override {
        if (!pages) return E_POINTER;
        pages->pElems = (GUID *)CoTaskMemAlloc(sizeof(GUID));
        if (!pages->pElems) { pages->cElems = 0; return E_OUTOFMEMORY; }
        pages->cElems = 1;
        pages->pElems[0] = CLSID_PS3EyeSettingsPage;
        return S_OK;
    }

    STDMETHODIMP Camera(wchar_t *id, int size) override { return wcscpy_s(id, size, sh_.camera().c_str()) ? E_FAIL : S_OK; }  // for the settings page

private:
    EyeFilter(LPUNKNOWN outer, HRESULT *hr, int entry, const CLSID &id) : CSource(L"PS3 Eye Camera", outer, id) {
        sh_.entry = entry;
        new EyePin(hr, this, sh_);  // the pin adds itself to the filter, which deletes it
    }
    Shared sh_;
};

#define ENTRY(n) {L"PS3 Eye Camera " L## #n, &kCamera<n>, EyeFilter::Create<n>, nullptr, nullptr}
CFactoryTemplate g_Templates[] = {{L"PS3 Eye Camera", &kCamera<1>, EyeFilter::Create<1>, nullptr, nullptr},
                                  ENTRY(2), ENTRY(3), ENTRY(4), ENTRY(5), ENTRY(6), ENTRY(7), ENTRY(8), ENTRY(9), ENTRY(10), ENTRY(11), ENTRY(12), ENTRY(13), ENTRY(14), ENTRY(15), ENTRY(16),
                                  {L"PS3 Eye Camera settings", &CLSID_PS3EyeSettingsPage, CreateSettingsPage, nullptr, nullptr}};
#undef ENTRY
int g_cTemplates = sizeof g_Templates / sizeof g_Templates[0];
static_assert(sizeof g_Templates / sizeof g_Templates[0] == ps3eye::kListed + 1);

static HRESULT registerCategory(bool add) {
    HRESULT hr = CoInitialize(nullptr);
    bool uninit = SUCCEEDED(hr);
    IFilterMapper2 *fm = nullptr;
    hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, (void **)&fm);
    for (int i = ps3eye::kAlways + 1; !add && i <= ps3eye::kListed; i++) ps3eye::nameEntry(i, L"");
    for (int i = 0; fm && i < ps3eye::kAlways && SUCCEEDED(hr); i++) {
        const std::wstring key = ps3eye::entryKey(i + 1);
        if (add) {
            REGPINTYPES types[3] = {{&MEDIATYPE_Video, kSubtypes[0]}, {&MEDIATYPE_Video, kSubtypes[1]}, {&MEDIATYPE_Video, kSubtypes[2]}};
            REGFILTERPINS2 pin = {REG_PINFLAG_B_OUTPUT, 1, 3, types, 0, nullptr, &PIN_CATEGORY_CAPTURE};
            REGFILTER2 rf = {2, MERIT_DO_NOT_USE};
            rf.cPins2 = 1;
            rf.rgPins2 = &pin;
            hr = fm->RegisterFilter(*g_Templates[i].m_ClsID, ps3eye::usualName(i + 1).c_str(), nullptr, &CLSID_VideoInputDeviceCategory, key.c_str(), &rf);
        } else {
            ps3eye::nameEntry(i + 1, L"");  // this user's own name for it, else the entry stays
            hr = fm->UnregisterFilter(&CLSID_VideoInputDeviceCategory, key.c_str(), *g_Templates[i].m_ClsID);
            if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) hr = S_OK;
        }
    }
    if (fm) fm->Release();
    if (uninit) CoUninitialize();
    return hr;
}

STDAPI DllRegisterServer() {
    HRESULT hr = AMovieDllRegisterServer2(TRUE);  // COM class (no filter setup data, so no legacy category)
    return FAILED(hr) ? hr : registerCategory(true);
}
STDAPI DllUnregisterServer() {
    HRESULT hr = registerCategory(false);
    HRESULT hr2 = AMovieDllRegisterServer2(FALSE);
    return FAILED(hr) ? hr : hr2;
}

extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE, ULONG, LPVOID);
BOOL APIENTRY DllMain(HANDLE h, DWORD reason, LPVOID reserved) { return DllEntryPoint((HINSTANCE)h, reason, reserved); }
