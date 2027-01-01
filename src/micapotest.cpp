// Self-check of ps3eye-mic.dll without installing it: drives it the way Windows' sound engine does, plain and aggregated,
// with separate and shared buffers, silent buffers and formats it should leave alone. Changes nothing on the PC.
#include <windows.h>
#include <initguid.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <mmreg.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "settings.h"
#include "testsettings.h"
DEFINE_GUID(CLSID_Ps3EyeMic, 0x6e2a4c64, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
#define CK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

struct Outer : IUnknown {
    long n = 1;
    IUnknown *in = nullptr;
    STDMETHODIMP QueryInterface(REFIID r, void **o) override {
        if (r == IID_IUnknown) return *o = this, AddRef(), S_OK;
        return in->QueryInterface(r, o);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++n; }
    STDMETHODIMP_(ULONG) Release() override { return --n; }
};

int wmain(int argc, wchar_t **argv) {
    testSettings();
    ps3eye::tellVideo(ps3eye::chosenCamera(), 0);  // a program that films now would have its whine taken away, and that leaves a trace in silence
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE m = LoadLibraryW(argc > 1 ? argv[1] : L"ps3eye-mic.dll");
    CK(m);
    auto getClass = (HRESULT(__stdcall *)(REFCLSID, REFIID, void **))GetProcAddress(m, "DllGetClassObject");
    auto canUnload = (HRESULT(__stdcall *)())GetProcAddress(m, "DllCanUnloadNow");
    IClassFactory *f;
    CK(getClass(CLSID_Ps3EyeMic, IID_IClassFactory, (void **)&f) == S_OK);
    const ps3eye::Settings s = ps3eye::loadSettings(ps3eye::chosenCamera());
    const int hold = argc > 3 && !wcscmp(argv[2], L"light") ? _wtoi(argv[3]) : 0;  // "light SECONDS": record at normal speed, to see the light blink
    for (int run = 0; run < (hold ? 1 : 6); run++) {
        const bool agg = run & 1, inPlace = run & 2, other = run >= 4;  // other: 48 kHz stereo, to pass unchanged
        const int ch = other ? 2 : 4, rate = other ? 48000 : 16000, fr = rate / 100;
        Outer out;
        IUnknown *u;
        CK(f->CreateInstance(agg ? &out : nullptr, IID_IUnknown, (void **)&u) == S_OK);
        out.in = u;
        IAudioProcessingObject *a;
        CK(u->QueryInterface(IID_PPV_ARGS(&a)) == S_OK);
        CK(!agg || out.n == 2);
        APOInitSystemEffects init = {};
        init.APOInit.cbSize = sizeof init, init.APOInit.clsid = CLSID_Ps3EyeMic;
        CK(a->Initialize(sizeof init, (BYTE *)&init) == S_OK);
        UNCOMPRESSEDAUDIOFORMAT uf = {KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, (DWORD)ch, 4, 32, (float)rate, 0};
        IAudioMediaType *mt;
        CK(CreateAudioMediaTypeFromUncompressedAudioFormat(&uf, &mt) == S_OK);
        static float x[960], y[960];
        float *dst = inPlace ? x : y;
        APO_CONNECTION_DESCRIPTOR ci = {APO_CONNECTION_BUFFER_TYPE_EXTERNAL, (UINT_PTR)x, (UINT32)fr, mt, APO_CONNECTION_DESCRIPTOR_SIGNATURE}, co = ci;
        co.pBuffer = (UINT_PTR)dst;
        APO_CONNECTION_DESCRIPTOR *pi = &ci, *po = &co;
        IAudioProcessingObjectConfiguration *cfg;
        IAudioProcessingObjectRT *rt;
        CK(a->QueryInterface(IID_PPV_ARGS(&cfg)) == S_OK && a->QueryInterface(IID_PPV_ARGS(&rt)) == S_OK);
        for (int again = 0; again < (hold ? 1 : 2); again++) {  // locked, unlocked and locked again, as when an app reopens the microphone
            { HRESULT hr = cfg->LockForProcess(1, &pi, 1, &po); if (hr) printf("lock: %08lx\n", hr); CK(hr == S_OK); }
            HNSTIME late = -1;
            CK(a->GetLatency(&late) == S_OK && late == (other || !s.micClean ? 0 : !s.micNoise ? 5000 : s.micNoise == ps3eye::kMicNoiseNeural ? 225000 : 100000));
            unsigned seed = 3;
            double in2 = 0, out2 = 0;
            for (int k = 0; k < (hold ? hold * 100 : 300); k++) {
                if (hold) Sleep(10);
                const bool silent = !hold && k >= 250;
                for (int i = 0; i < fr * ch; i++) x[i] = silent ? 7.f : 0.01f * ((int)((seed = seed * 1664525 + 1013904223) >> 8) / 8388608.f - 1);
                float x0[960];
                memcpy(x0, x, sizeof x0);
                APO_CONNECTION_PROPERTY qi = {(UINT_PTR)x, (UINT32)fr, silent ? BUFFER_SILENT : BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
                APO_CONNECTION_PROPERTY qo = {(UINT_PTR)dst, 0, BUFFER_INVALID, APO_CONNECTION_PROPERTY_SIGNATURE}, *ri = &qi, *ro = &qo;
                rt->APOProcess(1, &ri, 1, &ro);
                CK(qo.u32ValidFrameCount == (UINT32)fr && qo.u32BufferFlags != BUFFER_INVALID);
                if (other || !s.micClean) { CK(silent || !memcmp(x0, dst, sizeof(float) * fr * ch)); continue; }
                for (int i = 0; i < fr; i++) for (int c = 1; c < ch; c++) CK(dst[i * ch] == dst[i * ch + c]);
                for (int i = 0; i < fr * ch; i++) {
                    CK(fabsf(dst[i]) < 0.02f);  // a silent buffer's leftover contents (7.0) must not come through
                    if (k >= 100 && !silent) in2 += x0[i] * x0[i], out2 += dst[i] * dst[i];
                    if (silent && k >= 290) CK(fabsf(dst[i]) < 1e-6f);
                }
            }
            if (!other && s.micClean) printf("run %d: noise %.1f dB\n", run, 10 * log10(out2 / in2)), out2 = in2 ? out2 / in2 : 1;
            if (!other && s.micClean && s.micNoise) CK(out2 < (s.micStrength < 25 ? 0.5 : 0.05));
            CK(cfg->UnlockForProcess() == S_OK);
        }
        rt->Release(), cfg->Release(), a->Release(), mt->Release();
        CK(!agg || out.n == 1);
        CK(u->Release() == 0);
    }
    {  // whole numbers of 16 bits instead of floats: refused, or handed on unchanged and not a byte more
        IAudioProcessingObject *a;
        IAudioProcessingObjectConfiguration *cfg;
        CK(f->CreateInstance(nullptr, IID_PPV_ARGS(&a)) == S_OK && a->QueryInterface(IID_PPV_ARGS(&cfg)) == S_OK);
        APOInitSystemEffects init = {};
        init.APOInit.cbSize = sizeof init, init.APOInit.clsid = CLSID_Ps3EyeMic;
        CK(a->Initialize(sizeof init, (BYTE *)&init) == S_OK);
        UNCOMPRESSEDAUDIOFORMAT uf = {KSDATAFORMAT_SUBTYPE_PCM, 4, 2, 16, 16000, 0};
        IAudioMediaType *mt;
        CK(CreateAudioMediaTypeFromUncompressedAudioFormat(&uf, &mt) == S_OK);
        static short x[160 * 4], y[160 * 4];
        APO_CONNECTION_DESCRIPTOR ci = {APO_CONNECTION_BUFFER_TYPE_EXTERNAL, (UINT_PTR)x, 160, mt, APO_CONNECTION_DESCRIPTOR_SIGNATURE}, co = ci;
        co.pBuffer = (UINT_PTR)y;
        APO_CONNECTION_DESCRIPTOR *pi = &ci, *po = &co;
        const HRESULT hr = cfg->LockForProcess(1, &pi, 1, &po);
        printf("16-bit sound: %08lx\n", hr);
        CK(FAILED(hr));
        cfg->Release(), a->Release(), mt->Release();
    }
    CK(canUnload() == S_OK);
    puts("PASS");
    return 0;
}
