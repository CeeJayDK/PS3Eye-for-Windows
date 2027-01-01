// The microphone effect: an audio processing object (APO) that Windows' sound engine (audiodg.exe) runs on the PS3 Eye's
// microphone, so every app that picks "PS3 Eye Camera" gets the cleaned sound (MicClean). Not reached by apps that
// open the microphone in exclusive or raw mode.
// regsvr32 registers it and attaches it to every PS3 Eye microphone this PC knows; regsvr32 /u undoes both. Windows
// notices after a restart of the sound service (driver\mic-effect.ps1 does all of it).
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <BaseAudioProcessingObject.h>
#include <sddl.h>
#include <atomic>
#include <string>
#include <thread>
#include "micclean.h"
#include "miclight.h"
#include "settings.h"

using namespace ps3eye;

// {6E2A4C64-7F3B-4E0B-9B52-3D0C2E5A9E01}
DEFINE_GUID(CLSID_Ps3EyeMic, 0x6e2a4c64, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
static const wchar_t kClsid[] = L"{6E2A4C64-7F3B-4E0B-9B52-3D0C2E5A9E01}", kName[] = L"PS3 Eye microphone clean-up";
static std::atomic<long> g_refs{0};
static HMODULE g_mod;

namespace {

const wchar_t kEndpoints[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Capture";

std::wstring get(const std::wstring &key, const wchar_t *name) {
    wchar_t t[512];
    DWORD cb = sizeof t;
    return RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_SZ, nullptr, t, &cb) ? L"" : t;
}
std::wstring usbDevice(const std::wstring &endpoint) { return get(kEndpoints + (L"\\" + endpoint) + L"\\Properties", L"{b3f8fa53-0004-438e-9003-51a46e139bfc},2"); }

// The cameraId that belongs to a microphone: "...MI_01\6&1A2B3C4&1&0001" is "6&1a2b3c4&1&0000".
std::wstring portOf(const std::wstring &endpoint) {
    std::wstring d = usbDevice(endpoint);
    for (auto &c : d) c = towlower(c);
    d = d.substr(d.rfind(L'\\') + 1);
    return d.size() < 5 ? L"" : d.replace(d.size() - 4, 4, L"0000");
}

const APO_FLAG kFlags = (APO_FLAG)(APO_FLAG_DEFAULT | APO_FLAG_INPLACE);  // same format in and out, also in one buffer
const CRegAPOProperties<1> g_props(CLSID_Ps3EyeMic, kName, L"CeeJay.dk", 1, 0, __uuidof(IAudioSystemEffects), kFlags);

// The sound engine creates effects aggregated, so the object has an IUnknown of its own besides the outer one.
struct INonDelegating {
    virtual HRESULT __stdcall innerQuery(REFIID, void **) = 0;
    virtual ULONG __stdcall innerAddRef() = 0;
    virtual ULONG __stdcall innerRelease() = 0;
};

class MicEffect : public CBaseAudioProcessingObject, public IAudioSystemEffects, public INonDelegating {
public:
    explicit MicEffect(IUnknown *outer) : CBaseAudioProcessingObject(g_props) {
        outer_ = outer ? outer : (IUnknown *)static_cast<INonDelegating *>(this);
        g_refs++;
    }
    virtual ~MicEffect() { stopWatching(); g_refs--; }

    STDMETHODIMP QueryInterface(REFIID r, void **o) override { return outer_->QueryInterface(r, o); }
    STDMETHODIMP_(ULONG) AddRef() override { return outer_->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return outer_->Release(); }

    STDMETHODIMP innerQuery(REFIID r, void **o) override {
        if (!o) return E_POINTER;
        if (r == __uuidof(IUnknown)) *o = static_cast<INonDelegating *>(this);
        else if (r == __uuidof(IAudioProcessingObject)) *o = static_cast<IAudioProcessingObject *>(this);
        else if (r == __uuidof(IAudioProcessingObjectRT)) *o = static_cast<IAudioProcessingObjectRT *>(this);
        else if (r == __uuidof(IAudioProcessingObjectConfiguration)) *o = static_cast<IAudioProcessingObjectConfiguration *>(this);
        else if (r == __uuidof(IAudioSystemEffects)) *o = static_cast<IAudioSystemEffects *>(this);
        else return *o = nullptr, E_NOINTERFACE;
        ((IUnknown *)*o)->AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) innerAddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) innerRelease() override {
        long n = --refs_;
        if (!n) delete this;
        return n;
    }

    // Whose microphone this is: Windows gives the sound device's own properties, with its name in the registry.
    STDMETHODIMP Initialize(UINT32 size, BYTE *data) override {
        const HRESULT hr = CBaseAudioProcessingObject::Initialize(size, data);
        if (FAILED(hr) || !data || size < sizeof(APOInitSystemEffects) || !((APOInitSystemEffects *)data)->pAPOEndpointProperties) return hr;
        const PROPERTYKEY kGuid = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 4};  // PKEY_AudioEndpoint_GUID
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(((APOInitSystemEffects *)data)->pAPOEndpointProperties->GetValue(kGuid, &v)) && v.vt == VT_LPWSTR) port_ = portOf(v.pwszVal);
        PropVariantClear(&v);
        return hr;
    }
    STDMETHODIMP GetLatency(HNSTIME *t) override {
        if (!t) return E_POINTER;
        *t = clean_ ? (HNSTIME)engine_.delay() * 10000000 / MicClean::kRate : 0;
        return S_OK;
    }
    STDMETHODIMP LockForProcess(UINT32 ni, APO_CONNECTION_DESCRIPTOR **in, UINT32 no, APO_CONNECTION_DESCRIPTOR **out) override {
        HRESULT hr = CBaseAudioProcessingObject::LockForProcess(ni, in, no, out);
        if (FAILED(hr)) return hr;
        UNCOMPRESSEDAUDIOFORMAT f = {};
        hr = in[0]->pFormat->GetUncompressedAudioFormat(&f);
        ch_ = FAILED(hr) ? 0 : (int)f.dwSamplesPerFrame;
        // The camera only has this format. Anything else passes unchanged rather than being cleaned wrongly.
        clean_ = SUCCEEDED(hr) && f.fFramesPerSecond == MicClean::kRate && ch_ >= 1 && ch_ <= MicClean::kMaxCh;
        engine_.reset(clean_ ? ch_ : 1, true);  // Windows gives 10 ms at a time: whole blocks
        follow();
        stopWatching();
        light_ = &MicLight::on(port_), light_->start();
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (clean_ && stop_) watcher_ = std::thread([this] { watch(); });
        return S_OK;
    }
    STDMETHODIMP UnlockForProcess() override {
        stopWatching();
        return CBaseAudioProcessingObject::UnlockForProcess();
    }
    STDMETHODIMP_(void) APOProcess(UINT32, APO_CONNECTION_PROPERTY **in, UINT32, APO_CONNECTION_PROPERTY **out) override {
        if (MicLight *l = light_) l->heard();
        const UINT32 n = in[0]->u32ValidFrameCount;
        auto *src = (float *)in[0]->pBuffer, *dst = (float *)out[0]->pBuffer;
        out[0]->u32ValidFrameCount = n;
        out[0]->u32BufferFlags = in[0]->u32BufferFlags;
        if (in[0]->u32BufferFlags == BUFFER_INVALID) return;
        const size_t bytes = (size_t)n * GetSamplesPerFrame() * sizeof(float);
        if (!clean_) {
            if (src != dst) memcpy(dst, src, bytes);
            return;
        }
        if (in[0]->u32BufferFlags == BUFFER_SILENT) {  // its contents are undefined; what is still in the engine must come out
            memset(dst, 0, bytes);
            src = dst;
            out[0]->u32BufferFlags = BUFFER_VALID;
        }
        engine_.process(src, dst, (int)n);
    }

private:
    // Which camera is on the port can change while we run. Not told which port: the camera picked in the settings app.
    void follow() {
        const std::wstring camera = port_.empty() ? chosenCamera() : cameraOn(port_);
        engine_.set(loadSettings(camera)), engine_.video(videoOf(camera));
    }

    // Follows the settings app while sound runs. Own thread, as reading the registry has no place on the audio thread.
    void watch() {
        SettingsWatch w;  // made here: the notification belongs to the thread that asks for it
        HANDLE h[2] = {stop_, w.event()};
        follow();
        while (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            w.rearm();
            follow();
        }
    }
    void stopWatching() {
        if (stop_) SetEvent(stop_);
        if (watcher_.joinable()) watcher_.join();
        if (stop_) CloseHandle(stop_), stop_ = nullptr;
        if (light_) light_->stop(), light_ = nullptr;
    }

    IUnknown *outer_;
    std::wstring port_;  // cameraId
    std::atomic<long> refs_{1};
    int ch_ = 0;
    bool clean_ = false;
    MicClean engine_;
    HANDLE stop_ = nullptr;
    MicLight *light_ = nullptr;  // while our start() of it is still to be stopped
    std::thread watcher_;
};

struct Factory : IClassFactory {
    STDMETHODIMP QueryInterface(REFIID r, void **o) override {
        if (r == IID_IUnknown || r == IID_IClassFactory) return *o = this, S_OK;
        return *o = nullptr, E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown *outer, REFIID r, void **o) override {
        *o = nullptr;
        if (outer && r != __uuidof(IUnknown)) return CLASS_E_NOAGGREGATION;
        MicEffect *a = new (std::nothrow) MicEffect(outer);
        if (!a) return E_OUTOFMEMORY;
        HRESULT hr = a->innerQuery(r, o);
        a->innerRelease();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override { lock ? g_refs++ : g_refs--; return S_OK; }
} g_factory;

// ---- Registration.
const std::wstring kComKey = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsid;
const std::wstring kApoKey = std::wstring(L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\") + kClsid;
const wchar_t kFxAny[] = L"{D04E05A6-594B-4FB6-A80D-01AF5EED7D1D},0";    // PKEY_FX_Association
const wchar_t kFxMode[] = L"{D04E05A6-594B-4FB6-A80D-01AF5EED7D1D},6";   // PKEY_FX_ModeEffectClsid; in the stream slot (,5) apps can't open the microphone
const wchar_t kFxModes[] = L"{D3993A3F-99C2-4402-B5EC-A92A0367664B},6";  // PKEY_MFX_ProcessingModes_Supported_For_Streaming

LONG put(HKEY root, const std::wstring &key, const wchar_t *name, const std::wstring &v) {
    return RegSetKeyValueW(root, key.c_str(), name, REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2);
}
LONG put(HKEY root, const std::wstring &key, const wchar_t *name, DWORD v) {
    return RegSetKeyValueW(root, key.c_str(), name, REG_DWORD, &v, sizeof v);
}
bool same(const std::wstring &a, const wchar_t *b) { return !_wcsicmp(a.c_str(), b); }

void enablePrivilege(const wchar_t *name) {
    HANDLE t;
    TOKEN_PRIVILEGES p = {1};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &t)) return;
    if (LookupPrivilegeValueW(nullptr, name, &p.Privileges[0].Luid)) {
        p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(t, FALSE, &p, 0, nullptr, nullptr);
    }
    CloseHandle(t);
}

LONG createKey(const std::wstring &path, const wchar_t *sddl, DWORD options, DWORD *how) {
    SECURITY_ATTRIBUTES sa = {sizeof sa};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) return GetLastError();
    HKEY k;
    LONG e = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, options, KEY_ALL_ACCESS, &sa, &k, how);
    LocalFree(sa.lpSecurityDescriptor);
    if (!e) RegCloseKey(k);
    return e;
}

// Calls f with the FxProperties path of every PS3 Eye microphone Windows knows, also of USB ports not in use now.
template <class Fn> void eachMic(Fn f) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kEndpoints, 0, KEY_ENUMERATE_SUB_KEYS, &k)) return;
    wchar_t id[64];
    for (DWORD i = 0, n = 64; !RegEnumKeyExW(k, i, id, &n, nullptr, nullptr, nullptr, nullptr); i++, n = 64) {
        const std::wstring ep = std::wstring(kEndpoints) + L"\\" + id;
        std::wstring dev = usbDevice(id);
        for (auto &c : dev) c = towupper(c);
        if (dev.find(L"VID_1415&PID_2000") != std::wstring::npos) f(ep + L"\\FxProperties");
    }
    RegCloseKey(k);
}

// Administrators may not create keys under a sound device; the backup privilege can, without changing its owner or rights.
LONG attach(const std::wstring &fx) {
    if (same(get(fx, kFxMode), kClsid)) return 0;
    DWORD how = 0;
    LONG e = createKey(fx, L"D:P(A;CI;KA;;;BA)(A;CI;KA;;;SY)(A;CI;KR;;;LS)(A;CI;KR;;;BU)(A;CI;KR;;;AC)", REG_OPTION_BACKUP_RESTORE, &how);
    if (e) return e;
    if (how != REG_CREATED_NEW_KEY) return ERROR_ALREADY_EXISTS;  // another program's effect: left alone
    static const wchar_t modes[] = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}\0";  // AUDIO_SIGNALPROCESSINGMODE_DEFAULT
    e = put(HKEY_LOCAL_MACHINE, fx, kFxAny, std::wstring(L"{00000000-0000-0000-0000-000000000000}"));
    if (!e) e = RegSetKeyValueW(HKEY_LOCAL_MACHINE, fx.c_str(), kFxModes, REG_MULTI_SZ, modes, sizeof modes);
    if (!e) e = put(HKEY_LOCAL_MACHINE, fx, kFxMode, std::wstring(kClsid));
    if (e) RegDeleteKeyW(HKEY_LOCAL_MACHINE, fx.c_str());
    return e;
}

// The settings copy that the sound service's account can read (settings.cpp). The camera's Frame Server package makes
// the same one; an existing one is kept.
LONG makeShared() {
    DWORD how = 0;
    LONG e = createKey(L"SOFTWARE\\PS3 Eye Camera",
                       L"D:(A;CI;KA;;;BA)(A;CI;KA;;;SY)(A;CI;KR;;;LS)(A;CI;0x2001B;;;BU)", 0, &how);  // Users: read and set values
    if (!e && how == REG_CREATED_NEW_KEY) shareSettings();
    return e;
}

} // namespace

STDAPI DllGetClassObject(REFCLSID c, REFIID r, void **o) {
    if (!o) return E_POINTER;
    return c == CLSID_Ps3EyeMic ? g_factory.QueryInterface(r, o) : (*o = nullptr, CLASS_E_CLASSNOTAVAILABLE);
}
STDAPI DllCanUnloadNow() { return g_refs ? S_FALSE : S_OK; }

STDAPI DllUnregisterServer() {
    LONG e = 0;
    eachMic([&](const std::wstring &fx) {
        if (same(get(fx, kFxMode), kClsid))
            if (LONG x = RegDeleteTreeW(HKEY_LOCAL_MACHINE, fx.c_str())) e = x;
    });
    for (auto *k : {&kApoKey, &kComKey}) {
        LONG x = RegDeleteTreeW(HKEY_LOCAL_MACHINE, k->c_str());
        if (x && x != ERROR_FILE_NOT_FOUND) e = x;
    }
    return HRESULT_FROM_WIN32(e);
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(g_mod, path, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());
    const HKEY lm = HKEY_LOCAL_MACHINE;
    LONG e = put(lm, kComKey, nullptr, std::wstring(kName));
    if (!e) e = put(lm, kComKey + L"\\InprocServer32", nullptr, std::wstring(path));
    if (!e) e = put(lm, kComKey + L"\\InprocServer32", L"ThreadingModel", std::wstring(L"Both"));
    if (!e) e = put(lm, kApoKey, L"FriendlyName", std::wstring(kName));
    if (!e) e = put(lm, kApoKey, L"Copyright", std::wstring(L"CeeJay.dk"));
    if (!e) e = put(lm, kApoKey, L"APOInterface0", std::wstring(L"{5FA00F27-ADD6-499A-8A9D-6B98521FA75B}"));  // IAudioSystemEffects
    const struct { const wchar_t *name; DWORD v; } nums[] = {
        {L"MajorVersion", 1}, {L"MinorVersion", 0}, {L"Flags", (DWORD)kFlags}, {L"MinInputConnections", 1}, {L"MaxInputConnections", 1},
        {L"MinOutputConnections", 1}, {L"MaxOutputConnections", 1}, {L"MaxInstances", 0xFFFFFFFF}, {L"NumAPOInterfaces", 1}};
    for (auto &n : nums) if (!e) e = put(lm, kApoKey, n.name, n.v);
    if (!e) e = makeShared();
    enablePrivilege(SE_BACKUP_NAME), enablePrivilege(SE_RESTORE_NAME);
    if (!e) eachMic([&](const std::wstring &fx) { if (LONG x = attach(fx)) e = x; });
    return HRESULT_FROM_WIN32(e);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void *) {
    if (why == DLL_PROCESS_ATTACH) g_mod = h, DisableThreadLibraryCalls(h);
    return TRUE;
}
