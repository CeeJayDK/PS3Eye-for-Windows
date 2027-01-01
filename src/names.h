// What programs call the cameras and their microphones. Three lists of Windows: the DirectShow filters (filter.cpp; per user, no
// administrator rights), the cameras for Media Foundation programs, and the microphones (both with administrator rights: the
// settings app starts itself again with "/names" for those, and so does the setup).
#pragma once
#include <windows.h>
#include <setupapi.h>
#include <devpropdef.h>
#include <mmdeviceapi.h>
#include <string>
#include <vector>
#include "ps3eye.h"
#include "settings.h"
#pragma comment(lib, "ole32.lib")

namespace ps3eye {

inline std::wstring usualName(int number, const wchar_t *more = L"") { return L"PS3 Eye Camera " + std::to_wstring(number) + L" (CeeJay.dk" + more + L")"; }
inline std::wstring programName(const std::wstring &camera) {
    const std::wstring given = givenName(camera);
    return given.empty() ? usualName(cameraNumber(camera)) : given;
}

// A name as typed: without control characters or spaces around it, at most 40 long.
inline std::wstring tidyName(std::wstring s) {
    for (wchar_t &c : s) if (c < 32 || c == 127) c = L' ';
    s.erase(0, s.find_first_not_of(L' '));
    s = s.substr(0, 40);
    return s.substr(0, s.find_last_not_of(L' ') + 1);
}

// This user's name for an entry of the DirectShow list, for 64-bit and 32-bit programs: a copy of the installed entry, which Windows then
// shows instead of it. Empty: the installed one again. Over kAlways none is installed: a copy of the first with a class of its own.
inline void nameEntry(int number, const std::wstring &name) {
    if (number < 1 || number > kListed) return;
    const std::wstring key = std::wstring(L"Software\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\") + entryKey(number);
    const std::wstring first = key.substr(0, key.rfind(L'\\') + 1) + entryKey(1), own = entryClass(number);
    for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        HKEY from, to;
        if (name.empty()) { RegDeleteKeyExW(HKEY_CURRENT_USER, key.c_str(), view, 0); continue; }
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (number > kAlways ? first : key).c_str(), 0, KEY_QUERY_VALUE | view, &from)) continue;  // not installed for these programs
        if (!RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE | view, nullptr, &to, nullptr)) {
            wchar_t value[64];
            BYTE data[4096];
            for (DWORD i = 0;; i++) {
                DWORD len = _countof(value), type, cb = sizeof data;
                if (RegEnumValueW(from, i, value, &len, nullptr, &type, data, &cb)) break;
                RegSetValueExW(to, value, 0, type, data, cb);
            }
            if (number > kAlways) RegSetValueExW(to, L"CLSID", 0, REG_SZ, (const BYTE *)own.c_str(), (DWORD)(own.size() + 1) * sizeof(wchar_t));
            RegSetValueExW(to, L"FriendlyName", 0, REG_SZ, (const BYTE *)name.c_str(), (DWORD)(name.size() + 1) * sizeof(wchar_t));
            RegCloseKey(to);
        }
        RegCloseKey(from);
    }
}

inline void renameCamera(const std::wstring &camera, const std::wstring &name) {
    giveName(camera, name);
    nameEntry(cameraNumber(camera), name.empty() && cameraNumber(camera) > kAlways ? programName(camera) : name);
}

// An entry for this camera, if it has none yet: see kAlways.
inline void listCamera(const std::wstring &camera) {
    if (const int n = cameraNumber(camera); n <= kListed && !isListed(n)) nameEntry(n, programName(camera));
}

// The names in Windows' own lists, by the camera that is on each port now. write: puts them right. True: they all are.
// forget: the microphones get the name back that Windows gives them, and this user's own names leave the programs' list (the uninstaller).
// shortcut: after moving a camera to another port they are right again once someone renames a camera, fixes the microphone or runs the setup;
// to upgrade, let the settings app ask for it when it sees a difference.
inline bool windowsNames(bool write, bool forget = false) {
    if (forget) for (int i = 1; i <= kListed; i++) nameEntry(i, L"");
    bool right = true;
    auto cameraOf = [](const std::wstring &port) {  // empty: not sure which one it is, so its name is left alone
        bool sure;
        std::wstring is = cameraOn(port, &sure);
        return sure ? is : std::wstring();
    };
    if (write && !forget) whoIsWho();
    // The camera, for Media Foundation programs.
    static const GUID kCameras = {0xe5323777, 0xf976, 0x4f5b, {0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44}};  // KSCATEGORY_VIDEO_CAMERA
    HDEVINFO set = SetupDiGetClassDevsW(&kCameras, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA ifd = {sizeof ifd};
    for (DWORD i = 0; !forget && set != INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &kCameras, i, &ifd); i++) {
        BYTE buf[2048];
        auto *d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)buf;
        d->cbSize = sizeof *d;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, d, sizeof buf, nullptr, nullptr) || (CharLowerW(d->DevicePath), !wcsstr(d->DevicePath, L"vid_1415&pid_2000&mi_00"))) continue;
        const std::wstring camera = cameraOf(cameraId(d->DevicePath)), given = givenName(camera);
        if (camera.empty()) continue;
        const std::wstring name = given.empty() ? usualName(cameraNumber(camera), L", Media Foundation") : given + L" (Media Foundation)";
        HKEY k = SetupDiOpenDeviceInterfaceRegKey(set, &ifd, 0, write ? KEY_QUERY_VALUE | KEY_SET_VALUE : KEY_QUERY_VALUE);
        if (k == INVALID_HANDLE_VALUE) { right = false; continue; }
        wchar_t now[256] = L"";
        DWORD cb = sizeof now;
        const bool ours = !RegGetValueW(k, nullptr, L"CustomCaptureSourceClsid", RRF_RT_REG_SZ, nullptr, nullptr, nullptr);  // else another driver's
        if (ours && (RegGetValueW(k, nullptr, L"FriendlyName", RRF_RT_REG_SZ, nullptr, now, &cb) || name != now))
            right &= write && !RegSetValueExW(k, L"FriendlyName", 0, REG_SZ, (const BYTE *)name.c_str(), (DWORD)(name.size() + 1) * sizeof(wchar_t));
        RegCloseKey(k);
    }
    if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    // The microphones: the endpoint, which programs show as "Microphone (name)", and its device, which gives the name to new endpoints.
    static const PROPERTYKEY kDevice = {{0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}}, 2}, kName = {kDevice.fmtid, 6};
    IMMDeviceEnumerator *en = nullptr;
    IMMDeviceCollection *all = nullptr;
    UINT n = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->EnumAudioEndpoints(eCapture, forget ? DEVICE_STATEMASK_ALL : DEVICE_STATE_ACTIVE, &all))) all->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        IMMDevice *dev = nullptr;
        IPropertyStore *ps = nullptr;
        PROPVARIANT v, was;
        PropVariantInit(&v), PropVariantInit(&was);
        if (SUCCEEDED(all->Item(i, &dev)) && SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(kDevice, &v)) &&
            v.vt == VT_LPWSTR && (CharUpperW(v.pwszVal), wcsstr(v.pwszVal, L"USB\\VID_1415&PID_2000&MI_01\\"))) {  // "{1}.USB\VID_1415&PID_2000&MI_01\6&1A2B3C4&1&0001"
            std::wstring device = wcsstr(v.pwszVal, L"USB\\"), port = device.substr(device.rfind(L'\\') + 1);
            for (wchar_t &c : port) c = towlower(c);
            if (port.size() > 4) port.replace(port.size() - 4, 4, L"0000");  // the camera's part of the same USB device
            HDEVINFO one = SetupDiCreateDeviceInfoList(nullptr, nullptr);
            SP_DEVINFO_DATA info = {sizeof info};
            const bool found = SetupDiOpenDeviceInfoW(one, device.c_str(), nullptr, 0, &info);
            wchar_t usual[128] = L"";  // "USB Audio Device", in Windows' language
            if (forget && found) SetupDiGetDeviceRegistryPropertyW(one, &info, SPDRP_DEVICEDESC, nullptr, (BYTE *)usual, sizeof usual - 2, nullptr);
            const std::wstring camera = forget ? L"" : cameraOf(port), given = givenName(camera);
            std::wstring name = forget ? usual : camera.empty() ? L"" : given.empty() ? L"PS3 Eye Camera " + std::to_wstring(cameraNumber(camera)) : given;
            if (!name.empty() && (FAILED(ps->GetValue(kName, &was)) || was.vt != VT_LPWSTR || name != was.pwszVal)) {
                bool ok = false;
                if (write) {
                    ps->Release(), ps = nullptr;
                    PROPVARIANT to;
                    to.vt = VT_LPWSTR, to.pwszVal = &name[0];
                    ok = SUCCEEDED(dev->OpenPropertyStore(STGM_READWRITE, &ps)) && SUCCEEDED(ps->SetValue(kName, to)) && SUCCEEDED(ps->Commit());
                    ok &= found && SetupDiSetDeviceRegistryPropertyW(one, &info, SPDRP_FRIENDLYNAME, forget ? nullptr : (const BYTE *)name.c_str(), forget ? 0 : (DWORD)(name.size() + 1) * sizeof(wchar_t));
                }
                right &= ok;
            }
            if (write && found && !name.empty()) {  // the "3- " that Windows puts before a name when it has seen several of that name
                static const DEVPROPKEY kCounter = {kDevice.fmtid, 7};
                DWORD none = 0;
                SetupDiSetDevicePropertyW(one, &info, &kCounter, DEVPROP_TYPE_UINT32, (BYTE *)&none, sizeof none, 0);
            }
            SetupDiDestroyDeviceInfoList(one);
        }
        PropVariantClear(&v), PropVariantClear(&was);
        if (ps) ps->Release();
        if (dev) dev->Release();
    }
    if (all) all->Release();
    if (en) en->Release();
    return right;
}

} // namespace ps3eye
