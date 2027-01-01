// Tests ps3eye-mfsource.dll without Frame Server or any registration: loads it, creates the source through its
// class factory, reads frames through a Media Foundation source reader and reports rate, intervals, delay and
// picture level. mftest DLL race: four threads start and stop it at once. mftest buffers: its picture buffers alone, no camera. Usage: mftest DLL [WIDTH FPS nv12|yuy2 SECONDS [OUT.y]] ... (several modes in one run: a restart each)
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include <functional>
#include <thread>
#include <atomic>
#include <psapi.h>
#include "testsettings.h"
#include "mfbuffers.h"

DEFINE_GUID(CLSID_PS3EyeMediaSource, 0x6e2a4c63, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);

// A frame of the right size, and its brightness; anything else is no frame, and nothing of it is read.
static bool look(IMFSample *s, int W, int H, bool nv12, double *luma, const char *save) {
    IMFMediaBuffer *b;
    if (FAILED(s->ConvertToContiguousBuffer(&b))) return false;
    BYTE *p;
    DWORD len;
    bool ok = SUCCEEDED(b->Lock(&p, nullptr, &len));
    if (ok) {
        if ((ok = len == (DWORD)(nv12 ? W * H * 3 / 2 : W * H * 2))) {
            double sum = 0;
            for (int i = 0; i < W * H; i += 97) sum += nv12 ? p[i] : p[2 * i];
            *luma = sum / ((W * H + 96) / 97);
            if (FILE *f = nullptr; save && !fopen_s(&f, save, "wb")) { for (int i = 0; i < W * H; i++) fputc(nv12 ? p[i] : p[2 * i], f); fclose(f); }
        }
        b->Unlock();
    }
    b->Release();
    return ok;
}

static bool lookWorks() {  // a whole frame passes, a cut one doesn't
    bool ok = true;
    for (const DWORD len : {640 * 480 * 3 / 2, 640 * 240}) {
        IMFSample *s;
        IMFMediaBuffer *b;
        double luma;
        if (FAILED(MFCreateSample(&s)) || FAILED(MFCreateMemoryBuffer(len, &b))) return false;
        b->SetCurrentLength(len), s->AddBuffer(b), b->Release();
        ok &= look(s, 640, 480, true, &luma, nullptr) == (len == 640 * 480 * 3 / 2);
        s->Release();
    }
    return ok;
}

static int run(const std::function<HRESULT(IMFMediaSource **)> &make, int W, int H, int F, bool nv12, double secs, const char *save) {
    IMFMediaSource *src = nullptr;
    HRESULT hr = make(&src);
    if (FAILED(hr)) { printf("creating the source: 0x%08lX\n", hr); return 1; }
    IMFSourceReader *rd = nullptr;
    hr = MFCreateSourceReaderFromMediaSource(src, nullptr, &rd);
    if (FAILED(hr)) { printf("source reader 0x%08lX\n", hr); src->Shutdown(); src->Release(); return 1; }
    int found = -1, count = 0;
    for (DWORD i = 0;; i++) {
        IMFMediaType *t;
        if (FAILED(rd->GetNativeMediaType(0, i, &t))) break;
        count++;
        UINT32 w, h, n, d;
        GUID sub;
        MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &n, &d);
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        if (found < 0 && (int)w == W && (int)h == H && (int)(n / d) == F && sub == (nv12 ? MFVideoFormat_NV12 : MFVideoFormat_YUY2)) {
            found = (int)i;
            hr = rd->SetCurrentMediaType(0, nullptr, t);
        }
        t->Release();
    }
    printf("%d media types; %dx%d %d fps %s: %s (0x%08lX)\n", count, W, H, F, nv12 ? "NV12" : "YUY2", found < 0 ? "not offered" : "set", hr);
    if (found < 0 || FAILED(hr)) { rd->Release(); src->Shutdown(); src->Release(); return 1; }
    std::vector<double> iv, delay;
    double luma = 0;
    LONGLONG last = 0;
    int n = 0, gaps = 0, wrong = 0;
    bool failed = false;
    const LONGLONG t0 = MFGetSystemTime();
    while (MFGetSystemTime() - t0 < secs * 1e7) {
        DWORD flags = 0, stream;
        LONGLONG ts = 0;
        IMFSample *s = nullptr;
        hr = rd->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &ts, &s);
        const LONGLONG now = MFGetSystemTime();
        if (FAILED(hr)) { printf("ReadSample 0x%08lX\n", hr); failed = true; break; }
        if (flags & MF_SOURCE_READERF_STREAMTICK) gaps++;
        if (!s) continue;
        if (!look(s, W, H, nv12, &luma, n == 30 ? save : nullptr)) { wrong++, s->Release(); continue; }
        if (n > 0) iv.push_back((ts - last) / 1e4);
        if (n >= 10) delay.push_back((now - ts) / 1e4);
        last = ts;
        n++;
        s->Release();
    }
    const double el = (MFGetSystemTime() - t0) / 1e7;
    int skipped = 0;  // whole frames missing between the first and the last one read
    for (double v : iv) skipped += (int)(v * F / 1000 + 0.5) - 1;
    std::sort(iv.begin(), iv.end());
    std::sort(delay.begin(), delay.end());
    printf("  %d frames in %.1f s = %.2f fps; interval %.2f-%.2f ms (median %.2f); frame end to app %.2f ms median, %.2f max; "
           "skipped %d; luma %.0f; wrong frames %d, stream gaps %d\n", n, el, n / el, iv.empty() ? 0 : iv.front(), iv.empty() ? 0 : iv.back(),
           iv.empty() ? 0 : iv[iv.size() / 2], delay.empty() ? 0 : delay[delay.size() / 2], delay.empty() ? 0 : delay.back(), skipped, luma, wrong, gaps);
    rd->Release();
    src->Shutdown();
    src->Release();
    return n > 0 && !wrong && !failed ? 0 : 1;
}

static int highOf(const char *size) { const char *x = strchr(size, 'x'); return x ? atoi(x + 1) : atoi(size) * 3 / 4; }  // "640" or "640x360"

// A program that holds 1 to 12 pictures at a time: none is given out twice, nearly all come from the same few, and no page faults are left.
static int testBuffers() {
    const DWORD bytes = 640 * 480 * 2;
    auto faults = [] { PROCESS_MEMORY_COUNTERS c = {sizeof c}; GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c); return c.PageFaultCount; };
    int bad = 0;
    for (size_t held : {1, 3, 12}) {
        std::vector<IMFMediaBuffer *> has;
        DWORD before = 0;
        {
            Buffers all(bytes);
            for (int i = 0; i < 400; i++) {
                if (i == 100) before = faults();
                IMFMediaBuffer *b = nullptr;
                BYTE *p;
                if (FAILED(all.get(&b)) || FAILED(b->Lock(&p, nullptr, nullptr))) return 1;
                bad += std::count(has.begin(), has.end(), b) != 0;
                memset(p, i, bytes), b->Unlock();
                has.push_back(b);
                if (has.size() > held) { const size_t k = i % has.size(); has[k]->Release(), has.erase(has.begin() + k); }  // in any order
            }
            const double each = (faults() - before) / 300.0;
            printf("%zu held: %.1f page faults a picture\n", held, each);
            bad += held < 8 && each > 2;
        }
        for (IMFMediaBuffer *b : has) { BYTE *p; bad += FAILED(b->Lock(&p, nullptr, nullptr)); memset(p, 1, bytes), b->Unlock(); bad += b->Release() != 0; }  // the source is gone, the program's pictures are not
    }
    printf(bad ? "buffers: %d wrong\n" : "buffers: right\n", bad);
    return bad != 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "buffers")) { MFStartup(MF_VERSION); return testBuffers(); }
    if (argc < 2) { printf("usage: mftest DLL|camera [WIDTH FPS nv12|yuy2 SECONDS [OUT.y]]...\n"); return 2; }
    setvbuf(stdout, nullptr, _IONBF, 0);
    testSettings();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    if (!lookWorks()) { printf("the check of the frames itself fails\n"); return 1; }
    if (!strcmp(argv[1], "camera")) {  // as apps do: Windows' camera list (through Frame Server), the PS3 Eye by name
        IMFAttributes *a;
        MFCreateAttributes(&a, 1);
        a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        IMFActivate **devs = nullptr;
        UINT32 n = 0;
        HRESULT hr = MFEnumDeviceSources(a, &devs, &n);
        a->Release();
        printf("MFEnumDeviceSources 0x%08lX: %u camera(s)\n", hr, n);
        IMFActivate *eye = nullptr;
        for (UINT32 i = 0; i < n; i++) {
            WCHAR *name = nullptr, *link = nullptr;
            UINT32 len;
            devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len);
            devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &len);
            printf("  %u: %ls\n     %ls\n", i, name ? name : L"?", link ? link : L"?");
            if (!eye && link && wcsstr(link, L"vid_1415&pid_2000")) { eye = devs[i]; eye->AddRef(); }
            CoTaskMemFree(name);
            CoTaskMemFree(link);
        }
        for (UINT32 i = 0; i < n; i++) devs[i]->Release();
        CoTaskMemFree(devs);
        if (!eye) { printf("no PS3 Eye in the list\n"); return 1; }
        int bad = 0;
        for (int i = 2; i + 3 < argc; i += 4) {
            const char *save = i + 4 < argc && strstr(argv[i + 4], ".y") ? argv[i + 4] : nullptr;
            bad += run([&](IMFMediaSource **s) { return eye->ActivateObject(IID_PPV_ARGS(s)); }, atoi(argv[i]), highOf(argv[i]), atoi(argv[i + 1]),
                       !strcmp(argv[i + 2], "nv12"), atof(argv[i + 3]), save);
            eye->ShutdownObject();
            if (save) i++;
        }
        eye->Release();
        MFShutdown();
        return bad;
    }
    HMODULE m = LoadLibraryA(argv[1]);
    if (!m) { printf("cannot load %s (%lu)\n", argv[1], GetLastError()); return 1; }
    auto get = (HRESULT(WINAPI *)(REFCLSID, REFIID, void **))GetProcAddress(m, "DllGetClassObject");
    IClassFactory *cf = nullptr;
    HRESULT hr = get ? get(CLSID_PS3EyeMediaSource, IID_PPV_ARGS(&cf)) : E_FAIL;
    if (FAILED(hr)) { printf("DllGetClassObject 0x%08lX\n", hr); return 1; }
    int bad = 0;
    if (argc == 3 && !strcmp(argv[2], "race")) {
        IMFMediaSource *s = nullptr;
        IMFPresentationDescriptor *pd = nullptr;
        if (FAILED(cf->CreateInstance(nullptr, IID_PPV_ARGS(&s))) || FAILED(s->CreatePresentationDescriptor(&pd))) return 1;
        pd->SelectStream(0);
        std::vector<std::thread> all;
        for (int t = 0; t < 4; t++) all.emplace_back([=] {
            PROPVARIANT now;
            PropVariantInit(&now);
            for (const ULONGLONG until = GetTickCount64() + 5000; GetTickCount64() < until; Sleep(rand() % 20)) if ((rand() >> 4) % 3) s->Start(pd, nullptr, &now); else s->Stop();
        });
        for (auto &t : all) t.join();
        printf("started and stopped by four at once: still here\n");
        s->Stop(), s->Shutdown(), pd->Release(), s->Release();
        // Shut down while others start the stream they still hold and ask for its source: nothing may run or start afterwards.
        int late = 0;
        for (int i = 0; i < 12; i++) {
            PROPVARIANT now, v;
            PropVariantInit(&now);
            IMFMediaEvent *e = nullptr;
            IMFMediaStream2 *st = nullptr;
            if (FAILED(cf->CreateInstance(nullptr, IID_PPV_ARGS(&s))) || FAILED(s->CreatePresentationDescriptor(&pd))) return 1;
            pd->SelectStream(0);
            if (FAILED(s->Start(pd, nullptr, &now)) || FAILED(s->GetEvent(0, &e)) || FAILED(e->GetValue(&v)) || FAILED(v.punkVal->QueryInterface(IID_PPV_ARGS(&st)))) return 1;  // MENewStream
            PropVariantClear(&v), e->Release();
            all.clear();
            std::atomic<bool> closing{false}, over{false};
            all.emplace_back([&] { while (!over && !(st->SetStreamState(MF_STREAM_STATE_RUNNING) == S_OK && closing)) Sleep(1); });  // no more after that: another would stop it again
            for (int t = 0; t < 3; t++) all.emplace_back([&] {
                for (IMFMediaSource *of; !over; Sleep(0)) if (SUCCEEDED(st->GetMediaSource(&of))) of->Release();
            });
            Sleep(i * 40);
            closing = true;
            s->Shutdown(), pd->Release(), s->Release();
            Sleep(20);
            over = true;
            for (auto &t : all) t.join();
            MF_STREAM_STATE is = MF_STREAM_STATE_RUNNING;
            IMFMediaSource *of;
            st->GetStreamState(&is);
            late += is != MF_STREAM_STATE_STOPPED || st->SetStreamState(MF_STREAM_STATE_RUNNING) != MF_E_SHUTDOWN || st->GetMediaSource(&of) != MF_E_SHUTDOWN;
            st->Release();
        }
        printf("shut down while being started: %d of 12 still ran or could start\n", late), bad += late;
    }
    for (int i = 2; i + 3 < argc; i += 4) {
        const char *save = i + 4 < argc && strstr(argv[i + 4], ".y") ? argv[i + 4] : nullptr;
        bad += run([&](IMFMediaSource **s) { return cf->CreateInstance(nullptr, IID_PPV_ARGS(s)); }, atoi(argv[i]), highOf(argv[i]), atoi(argv[i + 1]), !strcmp(argv[i + 2], "nv12"), atof(argv[i + 3]), save);
        if (save) i++;
    }
    if (argc == 2) bad += run([&](IMFMediaSource **s) { return cf->CreateInstance(nullptr, IID_PPV_ARGS(s)); }, 640, 480, 60, true, 3, nullptr);
    cf->Release();
    auto canUnload = (HRESULT(WINAPI *)())GetProcAddress(m, "DllCanUnloadNow");
    printf("DllCanUnloadNow: %s\n", canUnload && canUnload() == S_OK ? "yes" : "no");
    MFShutdown();
    return bad;
}
