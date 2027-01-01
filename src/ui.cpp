// The filter's property page and the rundll32 settings window, both with the shared Panel.
#define ISOLATION_AWARE_ENABLED 1  // common controls 6 (themed) through the manifest below
#include <streams.h>
#include <shellapi.h>
#include <initguid.h>
#include "ui.h"
#include "panel.h"
#include "theme.h"
static_assert(ps3eye::Panel::kHeight == PAGE_HEIGHT);  // a window that is too low cuts off Defaults and Close
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using ps3eye::Settings;
using ps3eye::Panel;

namespace {

// Property page: changes show at once; Cancel puts back what was there when it opened.
class SettingsPage : public CBasePropertyPage {
public:
    SettingsPage(LPUNKNOWN outer, HRESULT *hr) : CBasePropertyPage(NAME("PS3 Eye settings"), outer, IDD_PAGE, IDS_TITLE) {}
    HRESULT OnConnect(IUnknown *filter) override {
        IPS3EyeWhich *w;
        wchar_t id[64] = L"";
        if (SUCCEEDED(filter->QueryInterface(IID_IPS3EyeWhich, (void **)&w))) w->Camera(id, 64), w->Release();
        panel_.setCamera(nullptr, id);
        return NOERROR;
    }
    HRESULT OnActivate() override { initial_ = panel_.settings(); return NOERROR; }
    HRESULT OnApplyChanges() override { initial_ = panel_.settings(); return NOERROR; }
    HRESULT OnDisconnect() override {
        if (m_bDirty) panel_.revert(initial_);  // closed without OK or Apply
        m_bDirty = FALSE;
        return NOERROR;
    }
    INT_PTR OnReceiveMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) override {
        if (panel_.handle(hwnd, msg, wp, lp, false)) {
            m_bDirty = TRUE;
            if (m_pPageSite) m_pPageSite->OnStatusChange(PROPPAGESTATUS_DIRTY);
            return TRUE;
        }
        if (msg == WM_INITDIALOG) return TRUE;
        return CBasePropertyPage::OnReceiveMessage(hwnd, msg, wp, lp);
    }

private:
    Panel panel_;
    Settings initial_;
};

INT_PTR CALLBACK windowProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    static Panel *panel;
    if (msg == WM_INITDIALOG) panel = (Panel *)lp;
    if (!panel) return FALSE;
    if (msg == WM_INITDIALOG) ps3eye::theme::frame(dlg);
    panel->handle(dlg, msg, wp, lp, true);
    return msg == WM_INITDIALOG;
}

} // namespace

CUnknown *WINAPI CreateSettingsPage(LPUNKNOWN outer, HRESULT *hr) {
    auto *p = new SettingsPage(outer, hr);
    if (!p) *hr = E_OUTOFMEMORY;
    return p;
}

// rundll32.exe "<path>\ps3eye-camera.ax",Settings
// Opens the settings app next to this file when it is there (installed), else this window.
extern "C" void CALLBACK SettingsW(HWND parent, HINSTANCE, LPWSTR, int) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_hInst, path, MAX_PATH);
    wchar_t *slash = n && n < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (slash && wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"PS3 Eye Camera.exe") == 0 &&
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES &&
        (INT_PTR)ShellExecuteW(parent, nullptr, path, nullptr, nullptr, SW_SHOWNORMAL) > 32)
        return;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Panel panel;
    const auto all = ps3eye::camerasInOrder();
    if (!all.empty()) panel.setCamera(nullptr, ps3eye::cameraOn(ps3eye::cameraId(all[0])));
    DialogBoxParamW(g_hInst, MAKEINTRESOURCEW(IDD_WINDOW), parent, windowProc, (LPARAM)&panel);
}
