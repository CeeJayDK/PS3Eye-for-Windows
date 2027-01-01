// Settings dialog: the filter's property page, and a window of its own for
//   rundll32.exe "<path>\ps3eye-camera.ax",Settings
#pragma once
#define IDD_PAGE 100
#define IDD_WINDOW 101
#define IDS_TITLE 102
#define PAGE_HEIGHT 210  // Panel::kHeight; ui.cpp checks that they are the same

#ifndef RC_INVOKED
#include <streams.h>
// {6E2A4C62-7F3B-4E0B-9B52-3D0C2E5A9E01}
DEFINE_GUID(CLSID_PS3EyeSettingsPage, 0x6e2a4c62, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
// {6E2A4C6C-7F3B-4E0B-9B52-3D0C2E5A9E01}: the filter tells its settings page which camera (cameraOn) it is for.
DEFINE_GUID(IID_IPS3EyeWhich, 0x6e2a4c6c, 0x7f3b, 0x4e0b, 0x9b, 0x52, 0x3d, 0x0c, 0x2e, 0x5a, 0x9e, 0x01);
struct IPS3EyeWhich : IUnknown { STDMETHOD(Camera)(wchar_t *id, int size) PURE; };
CUnknown *WINAPI CreateSettingsPage(LPUNKNOWN outer, HRESULT *hr);
#endif
