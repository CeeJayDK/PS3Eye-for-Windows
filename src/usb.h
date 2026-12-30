// Reaching the PS3 Eye's bridge chip through WinUSB: shared by the camera code (ps3eye.cpp) and the microphone's light.
#pragma once
#include <windows.h>
#include <winusb.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdio.h>
#include <mutex>
#include <string>
#include <vector>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace ps3eye {

static const GUID kInterfaceGuid = {0x4cff9941, 0xd72f, 0x4951, {0x92, 0x91, 0x03, 0xd8, 0xfc, 0x97, 0xfe, 0x30}};

// WinUSB device paths of attached PS3 Eyes. ports: with each, its USB port, like "9" or "2.4" (through a hub).
inline std::vector<std::wstring> listDevices(std::vector<std::wstring> *ports = nullptr) {
    std::vector<std::wstring> out;
    HDEVINFO set = SetupDiGetClassDevsW(&kInterfaceGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA ifd = {sizeof ifd};
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &kInterfaceGuid, i, &ifd); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        std::vector<BYTE> buf(need);
        auto *d = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)buf.data();
        d->cbSize = sizeof *d;
        SP_DEVINFO_DATA dev = {sizeof dev};
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, d, need, nullptr, &dev)) continue;
        out.push_back(d->DevicePath);
        if (!ports) continue;
        wchar_t at[128] = L"";  // "0000.0014.0000.009.000...": the controller, then the port on each hub
        SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_LOCATION_INFORMATION, nullptr, (BYTE *)at, sizeof at - sizeof *at, nullptr);
        std::wstring port;
        int part = 0;
        for (wchar_t *p = at; *p; part++) {
            const long n = wcstol(p, &p, 10);
            if (part > 2 && n > 0) port += (port.empty() ? L"" : L".") + std::to_wstring(n);
            if (*p) p++;
        }
        ports->push_back(port);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

// Where a camera is attached: the USB port Windows found it on. Which camera that is: cameraOn in settings.h
// (the instance part of the device path, like "6&1a2b3c4&1&0000"; safe in a file name).
inline std::wstring cameraId(const std::wstring &path) {
    size_t a = path.find(L'#');
    a = a == path.npos ? a : path.find(L'#', a + 1);
    std::wstring id = a == path.npos ? L"" : path.substr(a + 1, path.find(L'#', a + 1) - a - 1);
    for (wchar_t &c : id) c = iswalnum(c) || c == L'&' ? towlower(c) : L'_';
    return id;
}

// Whether this camera may sleep on USB while nothing uses it (driver/usb-sleep.ps1).
inline bool sleepAllowed(const std::wstring &id) {
    DWORD v = 0, cb = sizeof v;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, (L"SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_1415&PID_2000&MI_00\\" + id + L"\\Device Parameters").c_str(),
                         L"DeviceIdleEnabled", RRF_RT_REG_DWORD, nullptr, &v, &cb) && v;
}

// A diary to learn when a camera needs replugging: %LOCALAPPDATA%\PS3 Eye Camera\usb-sleep.log, in every app that uses one. What
// fails always, what goes well only for cameras that may sleep. The same line again is left out: apps keep trying.
inline void sleepDiary(const std::wstring &id, const std::wstring &what, bool failed = true) {
    static std::mutex lock;
    static std::wstring last;
    if (!failed && !sleepAllowed(id)) return;
    std::lock_guard<std::mutex> lk(lock);
    wchar_t dir[MAX_PATH], exe[MAX_PATH] = L"", line[600];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (last == id + what || !n || n >= MAX_PATH) return;
    last = id + what;
    GetModuleFileNameW(nullptr, exe, MAX_PATH - 1);
    const wchar_t *app = wcsrchr(exe, L'\\');
    SYSTEMTIME t;
    GetLocalTime(&t);
    const std::wstring folder = std::wstring(dir) + L"\\PS3 Eye Camera";
    CreateDirectoryW(folder.c_str(), nullptr);
    HANDLE f = CreateFileW((folder + L"\\usb-sleep.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    if (SetFilePointer(f, 0, nullptr, FILE_END) > 200000) SetFilePointer(f, 0, nullptr, FILE_BEGIN), SetEndOfFile(f);  // a few months
    swprintf_s(line, L"%04d-%02d-%02d %02d:%02d:%02d  %.40s  %.80s  %.200s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, id.c_str(), app ? app + 1 : exe, what.c_str());
    char out[1200];
    DWORD put;
    const int len = WideCharToMultiByte(CP_UTF8, 0, line, -1, out, sizeof out, nullptr, nullptr);
    if (len > 1) WriteFile(f, out, len - 1, &put, nullptr);
    CloseHandle(f);
}

inline void closeUsb(HANDLE &file, WINUSB_INTERFACE_HANDLE &usb) {
    if (usb) WinUsb_Free(usb);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    usb = nullptr, file = INVALID_HANDLE_VALUE;
}

// One program at a time can have the camera. waitMs: how long to keep trying while another has it.
inline bool openUsb(const std::wstring &path, HANDLE &file, WINUSB_INTERFACE_HANDLE &usb, DWORD waitMs) {
    for (const ULONGLONG until = GetTickCount64() + waitMs;; Sleep(2)) {
        usb = nullptr;
        file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (file != INVALID_HANDLE_VALUE && WinUsb_Initialize(file, &usb)) break;
        const DWORD error = GetLastError();  // ERROR_ACCESS_DENIED: another app has the camera
        usb = nullptr;
        closeUsb(file, usb);
        SetLastError(error);
        if (GetTickCount64() >= until) return false;
    }
    ULONG ms = 500;
    WinUsb_SetPipePolicy(usb, 0, PIPE_TRANSFER_TIMEOUT, sizeof ms, &ms);
    return true;
}

inline void bridgeWrite(WINUSB_INTERFACE_HANDLE usb, uint16_t reg, uint8_t val) {
    WINUSB_SETUP_PACKET s = {0x40, 0x01, 0x00, reg, 1};  // vendor, device, OUT
    ULONG n;
    WinUsb_ControlTransfer(usb, s, &val, 1, &n, nullptr);
}

inline bool bridgeAnswers(WINUSB_INTERFACE_HANDLE usb, uint16_t reg, uint8_t &val) {
    WINUSB_SETUP_PACKET s = {0xC0, 0x01, 0x00, reg, 1};  // vendor, device, IN
    ULONG n = 0;
    return WinUsb_ControlTransfer(usb, s, &val, 1, &n, nullptr) && n == 1;
}

inline uint8_t bridgeRead(WINUSB_INTERFACE_HANDLE usb, uint16_t reg) {  // 0 if it doesn't answer
    uint8_t val = 0;
    return bridgeAnswers(usb, reg, val) ? val : 0;
}

inline void redLight(WINUSB_INTERFACE_HANDLE usb, bool on) {  // 0x21 bit 7 = direction, 0x23 bit 7 = output
    bridgeWrite(usb, 0x21, bridgeRead(usb, 0x21) | 0x80);
    const uint8_t d = bridgeRead(usb, 0x23);
    bridgeWrite(usb, 0x23, on ? d | 0x80 : d & ~0x80);
    if (!on) bridgeWrite(usb, 0x21, bridgeRead(usb, 0x21) & ~0x80);
}

} // namespace ps3eye
