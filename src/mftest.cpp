// Tests ps3eye-mfsource.dll without Frame Server or any registration: loads it, creates the source through its
// class factory, reads frames through a Media Foundation source reader and reports rate, intervals, delay and
// picture level. mftest DLL race: four threads start and stop it at once. Usage: mftest DLL [WIDTH FPS nv12|yuy2 SECONDS [OUT.y]] ... (several modes in one run: a restart each)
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
#include "testsettings.h"

DEFINE_GUID(CLSID_PS3EyeMediaSource, 0x6e2a4c63, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);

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
    int n = 0, gaps = 0, wrongSize = 0;
    const LONGLONG t0 = MFGetSystemTime();
    while (MFGetSystemTime() - t0 < secs * 1e7) {
        DWORD flags = 0, stream;
        LONGLONG ts = 0;
        IMFSample *s = nullptr;
        hr = rd->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &ts, &s);
        const LONGLONG now = MFGetSystemTime();
        if (FAILED(hr)) { printf("ReadSample 0x%08lX\n", hr); break; }
        if (flags & MF_SOURCE_READERF_STREAMTICK) gaps++;
        if (!s) continue;
        IMFMediaBuffer *b;
        if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) {
            BYTE *p;
            DWORD len;
            if (SUCCEEDED(b->Lock(&p, nullptr, &len))) {
                if (len != (DWORD)(nv12 ? W * H * 3 / 2 : W * H * 2)) wrongSize++;
                double sum = 0;
                for (int i = 0; i < W * H; i += 97) sum += nv12 ? p[i] : p[2 * i];
                luma = sum / ((W * H + 96) / 97);
                if (save && n == 30) {
                    FILE *f = fopen(save, "wb");
                    if (f) { for (int i = 0; i < W * H; i++) fputc(nv12 ? p[i] : p[2 * i], f); fclose(f); }
                }
                b->Unlock();
            }
            b->Release();
        }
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
           "skipped %d; luma %.0f; wrong sizes %d, stream gaps %d\n", n, el, n / el, iv.empty() ? 0 : iv.front(), iv.empty() ? 0 : iv.back(),
           iv.empty() ? 0 : iv[iv.size() / 2], delay.empty() ? 0 : delay[delay.size() / 2], delay.empty() ? 0 : delay.back(), skipped, luma, wrongSize, gaps);
    rd->Release();
    src->Shutdown();
    src->Release();
    return n > 0 ? 0 : 1;
}

static int highOf(const char *size) { const char *x = strchr(size, 'x'); return x ? atoi(x + 1) : atoi(size) * 3 / 4; }  // "640" or "640x360"

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: mftest DLL|camera [WIDTH FPS nv12|yuy2 SECONDS [OUT.y]]...\n"); return 2; }
    testSettings();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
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
