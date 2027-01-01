// The registered filter in a real DirectShow graph, with a renderer that only counts:
//   graphtest [cycles]   (default 20)
//   graphtest FILE.ax [exposure]   that build of the filter, not registered: rates and levels, and what an exposure time comes to; with
//                                  "exposure" only that
// Both with settings of their own (testsettings.h).
// For each format and two modes it streams 2 s and reports frame rate and how old frames
// are on arrival (stream time now - sample start, the time since the frame's last USB
// transfer). Then it starts and stops the graph `cycles` times with settings changes in
// between, and compares memory, handles, threads and page faults before and after.
#include <streams.h>
#include <initguid.h>
#include <ks.h>
#include <ksmedia.h>
#include <vidcap.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <vector>
#include <algorithm>
#include "settings.h"
#include "testsettings.h"

DEFINE_GUID(CLSID_PS3EyeCamera, 0x6e2a4c61, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
DEFINE_GUID(CLSID_CountRenderer, 0x1a2b3c4d, 0x1111, 0x2222, 0x33, 0x33, 0x44, 0x44, 0x55, 0x55, 0x66, 0x66);

class CountRenderer : public CBaseRenderer {
public:
    CountRenderer(HRESULT *hr) : CBaseRenderer(CLSID_CountRenderer, NAME("count"), nullptr, hr) {}
    HRESULT CheckMediaType(const CMediaType *mt) override { return *mt->Type() == MEDIATYPE_Video ? S_OK : E_FAIL; }
    HRESULT ShouldDrawSampleNow(IMediaSample *, REFERENCE_TIME *, REFERENCE_TIME *) override { return S_OK; }
    HRESULT DoRenderSample(IMediaSample *s) override {
        REFERENCE_TIME a, b;
        CRefTime now;
        if (SUCCEEDED(s->GetTime(&a, &b)) && SUCCEEDED(StreamTime(now)))  // our filter adds 2 ms
            ages.push_back((now.m_time - a) / 10000.0 + 2), future += a > now.m_time + 10000000;
        frames++;
        BYTE *p;
        const long n = s->GetActualDataLength();
        double sum = 0;
        if (SUCCEEDED(s->GetPointer(&p))) for (long i = 0; i < n; i += 97) sum += p[i];
        level = sum / (n / 97 + 1);
        return S_OK;
    }
    std::vector<double> ages;
    int frames = 0, future = 0;  // the second: due more than a second later, so Windows' own renderers would stand still
    double level = 0;  // mean byte of the last frame
};

static void check(HRESULT hr, const char *what) {
    if (FAILED(hr)) { printf("%s failed: 0x%08lx\n", what, hr); exit(1); }
}

struct Usage { SIZE_T priv; DWORD handles, threads, faults; };
static Usage usage() {
    Usage u = {};
    GetProcessHandleCount(GetCurrentProcess(), &u.handles);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);  // costs thousands of page faults itself,
    THREADENTRY32 te = {sizeof te};                                 // so the counters are read after it
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == GetCurrentProcessId()) u.threads++;
    CloseHandle(snap);
    PROCESS_MEMORY_COUNTERS_EX c = {sizeof c};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&c, sizeof c);
    u.priv = c.PrivateUsage, u.faults = c.PageFaultCount;
    return u;
}

static DWORD faults() {  // nothing else, so the reading itself causes none
    PROCESS_MEMORY_COUNTERS c = {sizeof c};
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    return c.PageFaultCount;
}

int main(int argc, char **argv) {
    // graphtest {CLSID}: another camera filter (for example CL-Eye's), its first formats only, settings untouched.
    CLSID other = GUID_NULL;
    if (argc > 1 && argv[1][0] == '{') {
        wchar_t w[64];
        MultiByteToWideChar(CP_ACP, 0, argv[1], -1, w, 64);
        if (FAILED(CLSIDFromString(w, &other))) { printf("bad CLSID\n"); return 2; }
    }
    const bool file = argc > 1 && strstr(argv[1], ".ax");
    // Never the user's settings, for the registered filter either: a test that is stopped halfway can't put them back.
    if (other == GUID_NULL && !testSettings()) { printf("set PS3EYE_TEST_CAMERA to a camera's id\n"); return 2; }
    int cycles = other != GUID_NULL ? 0 : argc > 1 ? atoi(argv[1]) : 20;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const std::wstring camera = ps3eye::cameraNumbered(1);  // the first entry's
    IGraphBuilder *graph;
    IBaseFilter *cam;
    check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder, (void **)&graph), "graph");
    if (file) {
        HMODULE m = LoadLibraryA(argv[1]);
        auto get = m ? (LPFNGETCLASSOBJECT)GetProcAddress(m, "DllGetClassObject") : nullptr;
        IClassFactory *cf;
        check(get ? get(CLSID_PS3EyeCamera, IID_IClassFactory, (void **)&cf) : E_FAIL, "load the file");
        check(cf->CreateInstance(nullptr, IID_IBaseFilter, (void **)&cam), "camera filter");
        cf->Release();
        for (int n = 1; n <= ps3eye::kListed; n++) {  // every camera's entry has its class in the file
            CLSID is;
            check(CLSIDFromString(ps3eye::entryClass(n).c_str(), &is), "an entry's class");
            check(get(is, IID_IClassFactory, (void **)&cf), "an entry's class in the file");
            IBaseFilter *one;
            check(cf->CreateInstance(nullptr, IID_IBaseFilter, (void **)&one), "an entry's filter");
            CLSID says;
            check(one->GetClassID(&says) == S_OK && says == is ? S_OK : E_FAIL, "an entry's filter's own class");
            one->Release(), cf->Release();
        }
    } else check(CoCreateInstance(other != GUID_NULL ? other : CLSID_PS3EyeCamera, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, (void **)&cam), "camera filter");
    HRESULT hr = S_OK;
    auto *ren = new CountRenderer(&hr);
    ren->AddRef();
    check(graph->AddFilter(cam, L"camera"), "add camera");
    check(graph->AddFilter(ren, L"renderer"), "add renderer");
    IEnumPins *ep;
    IPin *out, *in;
    cam->EnumPins(&ep);
    ep->Next(1, &out, nullptr);
    ep->Release();
    in = ren->GetPin(0);
    IAMStreamConfig *cfg;
    check(out->QueryInterface(IID_IAMStreamConfig, (void **)&cfg), "IAMStreamConfig");
    IMediaControl *mc;
    graph->QueryInterface(IID_IMediaControl, (void **)&mc);
    int count, size, bad = 0;
    cfg->GetNumberOfCapabilities(&count, &size);
    printf("%d formats\n", count);

    auto run = [&](int cap, DWORD ms, bool print) {
        AM_MEDIA_TYPE *mt;
        VIDEO_STREAM_CONFIG_CAPS caps;
        cfg->GetStreamCaps(cap, &mt, (BYTE *)&caps);
        graph->Disconnect(out);
        graph->Disconnect(in);
        check(cfg->SetFormat(mt), "SetFormat");
        check(graph->ConnectDirect(out, in, mt), "connect");
        auto *v = (VIDEOINFOHEADER *)mt->pbFormat;
        ren->ages.clear();
        ren->frames = 0;
        check(mc->Run(), "run");
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        Sleep(ms);
        int n = ren->frames;
        QueryPerformanceCounter(&b);
        mc->Stop();
        if (print) {
            std::vector<double> ag = ren->ages;
            std::sort(ag.begin(), ag.end());
            char fcc[5] = {};
            memcpy(fcc, &v->bmiHeader.biCompression, 4);
            printf("%dx%d %s %2.0f fps: %d frames (%.1f fps incl. start), age on arrival median %.2f ms, max %.2f, level %.0f\n",
                   v->bmiHeader.biWidth, v->bmiHeader.biHeight, v->bmiHeader.biCompression ? fcc : "RGB",
                   1e7 / v->AvgTimePerFrame, n, n * (double)f.QuadPart / (b.QuadPart - a.QuadPart),
                   ag.empty() ? 0 : ag[ag.size() / 2], ag.empty() ? 0 : ag.back(), ren->level);
        }
        DeleteMediaType(mt);
    };
    if (file) {  // 640@75, 320@187 and the last five 4:3 modes (120, 100, 375, 300 and 250 fps), then those of 640x360 and 640x400, and the fastest
        for (int c = argc > 2 ? count : 0; c < count; c++)
            if (c / 3 == 1 || c / 3 == 6 || c >= count - 66) run(c, 1500, true);
        // An exposure of 2^-7 s in sensor lines, by the mode: 320x240 has fewer and longer ones.
        IKsTopologyInfo *nodes;
        ICameraControl *cc;
        check(cam->QueryInterface(__uuidof(IKsTopologyInfo), (void **)&nodes), "nodes");
        check(nodes->CreateNodeInstance(0, __uuidof(ICameraControl), (void **)&cc), "camera control");
        for (const auto &m : {std::pair<int, int>{0, 239}, {12, 130}, {22, 239}, {29, 239}}) {  // 640x480, 320x240, 640x360 and 640x400, all at 60
            run(m.first * 3, 700, false);
            long v = 0, f = 0;
            cc->put_Exposure(-7, CameraControl_Flags_Manual), cc->get_Exposure(&v, &f);
            const int lines = ps3eye::loadSettings(camera).exposure;
            printf("exposure 2^-7 s: %d lines, read back as %ld%s\n", lines, v, lines == m.second && v == -7 ? "" : " FAIL"), bad += lines != m.second || v != -7;
        }
        cc->Release(), nodes->Release();
    }
    if (ren->future) printf("%d pictures with a time far ahead FAIL\n", ren->future), bad += ren->future;
    if (other != GUID_NULL || file) {
        for (int c = 0; !file && c < count && c < 3; c++) run(c, 2000, true);
        mc->Release(); cfg->Release(); out->Release(); graph->Release(); cam->Release();
        return bad;
    }
    // Modes: index 0 is 640@60; 3 formats per mode. 640@75 is mode 1, 320@187 is mode 6.
    if (cycles > 0)
        for (int mode : {1, 6})
            for (int f = 0; f < 3; f++) run(mode * 3 + f, 2000, true);

    auto stress = [&] {
        for (int i = 0; i < cycles; i++) {
            ps3eye::Settings s;  // change settings while streaming
            s.denoise = i & 1, s.mirror = (i >> 1) & 1, s.autoExposure = (i % 3) != 0, s.saturation = 50 + i;
            ps3eye::saveSettings(s, camera);
            run((i % 3) + (i % 2 ? 18 : 3), 300, false);
        }
        run(2, 1000, false);
    };
    stress();  // the first round allocates what is kept (noise filter state, buffers)
    Usage u0 = usage();
    stress();  // the second must not add anything
    Usage u1 = usage();
    printf("after %d start/stop cycles: private bytes %+lld KB, handles %+ld, threads %+ld\n", cycles,
           ((long long)u1.priv - (long long)u0.priv) / 1024, (long)u1.handles - (long)u0.handles,
           (long)u1.threads - (long)u0.threads);

    // Steady streaming: page faults per second, per format at 640x480 75 fps.
    for (int cap = 3; cap < 6; cap++) {
        AM_MEDIA_TYPE *mt;
        VIDEO_STREAM_CONFIG_CAPS caps;
        cfg->GetStreamCaps(cap, &mt, (BYTE *)&caps);
        graph->Disconnect(out), graph->Disconnect(in);
        cfg->SetFormat(mt);
        graph->ConnectDirect(out, in, mt);
        DeleteMediaType(mt);
        ren->ages.reserve(100000);
        mc->Run();
        Sleep(1000);
        Usage s0 = usage();
        DWORD f0 = faults();
        Sleep(3000);
        DWORD f1 = faults();
        Usage s1 = usage();
        mc->Stop();
        printf("steady, format %d of 640x480 75 fps, 3 s: page faults %lu, private bytes %+lld KB, private total %llu KB\n", cap % 3,
               f1 - f0, ((long long)s1.priv - (long long)s0.priv) / 1024, (unsigned long long)s1.priv / 1024);
    }

    cfg->Release(), mc->Release(), out->Release();
    graph->RemoveFilter(ren), graph->RemoveFilter(cam);
    cam->Release(), ren->Release(), graph->Release();
    CoUninitialize();
    return 0;
}
