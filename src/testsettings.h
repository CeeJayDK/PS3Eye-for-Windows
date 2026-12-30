// For the test programs: PS3EYE_TEST_CAMERA=<cameraOn its port, not the port> gives this process default settings and that camera, in a registry
// key of its own that disappears with it, so that a test neither uses nor changes the user's settings.
// PS3EYE_TEST_HDR=1: two exposures in turn all the time (manual exposure, so automatic exposure can't find one enough).
// The copy in HKEY_LOCAL_MACHINE is not written then (PS3EYE_NO_COPY).
#pragma once
#include <windows.h>
#include <stdio.h>
#include <string>
#include <utility>

static wchar_t testKey[64];  // one per process: two tests may run at once, on two cameras

static bool testSettings() {
    wchar_t id[200];
    if (!GetEnvironmentVariableW(L"PS3EYE_TEST_CAMERA", id, 200)) return false;
    SetEnvironmentVariableW(L"PS3EYE_NO_COPY", L"1");
    HKEY own, k;
    const DWORD first = 1;  // the filter's first entry opens it
    swprintf(testKey, 64, L"SOFTWARE\\PS3 Eye Camera test %lu", GetCurrentProcessId());
    if (RegCreateKeyExW(HKEY_CURRENT_USER, testKey, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own, nullptr) ||
        RegCreateKeyExW(own, L"SOFTWARE\\PS3 Eye Camera", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &k, nullptr) ||
        RegSetValueExW(k, L"camera", 0, REG_SZ, (const BYTE *)id, (DWORD)(wcslen(id) + 1) * sizeof(wchar_t)) ||
        RegSetValueExW(k, (std::wstring(L"number ") + id).c_str(), 0, REG_DWORD, (const BYTE *)&first, sizeof first) ||
        RegOverridePredefKey(HKEY_CURRENT_USER, own)) {
        printf("no private settings, stopping\n");
        exit(1);
    }
    if (GetEnvironmentVariableW(L"PS3EYE_TEST_HDR", nullptr, 0))
        for (const auto &v : {std::pair<const wchar_t *, DWORD>{L"hdr", 1}, {L"autoExposure", 0}}) RegSetValueExW(k, v.first, 0, REG_DWORD, (const BYTE *)&v.second, 4);
    RegCloseKey(k);
    atexit([] {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        RegDeleteTreeW(HKEY_CURRENT_USER, testKey);
    });
    return true;
}
