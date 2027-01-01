// paneltest: clicks the settings panel's step buttons and sliders and checks what they save, in a registry key of its own, so
// the user's settings and the camera aren't touched. With a folder it also saves a picture of each tab there.
//   paneltest [FOLDER]
#include <windows.h>
#include <commctrl.h>
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "../../src/app.h"
#include "../../src/panel.h"
#include "../../src/soundgraph.h"
#include "../../src/theme.h"
#include "../../src/darkwindow.h"
#include "../../src/settings.h"
#include <functional>
#include <thread>
using namespace ps3eye;
static Panel panel(true), wide;  // as in the settings app, and as in other programs
static int bad;
static const wchar_t kEye[] = L"6&aa&1&0000";  // the camera whose settings these are
#define CHECK(x) ((x) ? (void)0 : (void)(bad++, printf("FAILED line %d: %s\n", __LINE__, #x)))

static INT_PTR CALLBACK proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    panel.handle(dlg, msg, wp, lp, false);
    return msg == WM_INITDIALOG;
}

static INT_PTR CALLBACK wideProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    wide.handle(dlg, msg, wp, lp, true);
    return msg == WM_INITDIALOG;
}

// A -20 dB tone at 1 kHz comes out at -23 dB (its mean power) and at 1 kHz, in blocks of any size.
static void soundGraph() {
    static ps3eye::SoundGraph g;
    double quiet = 0, loud = 0;
    for (int i = 0, n; i < 32000; i += n) {
        std::vector<float> x(n = 100 + i % 700);
        for (int k = 0; k < n; k++) x[k] = (float)(0.1 * sin(2 * 3.14159265358979 * 1000 * (i + k) / 16000));
        CHECK(g.range(g.kRaw, quiet, loud) == (i >= 16000) || (i > 15800 && i < 16200));
        g.add(g.kRaw, x);
    }
    CHECK(g.range(g.kRaw, quiet, loud) && fabs(quiet + 23) < 0.2 && fabs(loud + 23) < 0.2 && g.strongest(g.kRaw) == 1000);
    CHECK(!g.range(g.kClean, quiet, loud));
    // Sound that comes in uneven portions still glides by: every step on the screen is within 4 % of the same size.
    double due = 0, was = 0, least = 9, most = 0;
    for (int f = 0; f < 60 * 8; f++) {
        for (due += 16000 / 60.0; due >= 640 + f % 3 * 160;) g.add(g.kRaw, std::vector<float>(640 + f % 3 * 160)), due -= 640 + f % 3 * 160;
        g.advance(1 / 60.0);
        const double at = g.edge(g.kRaw);
        if (f >= 60 * 4) least = (std::min)(least, at - was), most = (std::max)(most, at - was);
        was = at;
    }
    printf("sound graph: steps of %.3f to %.3f columns, 2.083 meant\n", least, most);
    CHECK(least > 2.0 && most < 2.17);
}

// No control covers another or sticks out, on any tab.
// stacked: tabs without a second column of their own must leave its place free; the settings app puts things there.
static void arranged(HWND dlg, int width, int height, bool stacked = false) {
    RECT all = {0, 0, width, height};
    MapDialogRect(dlg, &all);
    HWND tabs = FindWindowExW(dlg, nullptr, WC_TABCONTROLW, nullptr);
    for (int t = 0; t < TabCtrl_GetItemCount(tabs); t++) {
        TabCtrl_SetCurSel(tabs, t);
        NMHDR n = {tabs, (UINT_PTR)GetDlgCtrlID(tabs), (UINT)TCN_SELCHANGE};
        SendMessageW(dlg, WM_NOTIFY, n.idFrom, (LPARAM)&n);
        std::vector<RECT> seen;
        for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            RECT r, both;
            if (c == tabs || !IsWindowVisible(c)) continue;
            GetWindowRect(c, &r), MapWindowPoints(nullptr, dlg, (POINT *)&r, 2);
            RECT place = {0, Panel(true).second(t < 5 ? t : 0).y, 0, height - 23};
            MapDialogRect(dlg, &place);
            if (stacked && (t == Panel::kCameraTab || t == Panel::kWhiteTab || t == Panel::kSoundTab)) CHECK(r.bottom <= place.top || r.top >= place.bottom);
            CHECK(r.left >= 0 && r.top >= 0 && r.right <= all.right && r.bottom <= all.bottom);
            for (const RECT &s : seen) CHECK(!IntersectRect(&both, &r, &s));
            seen.push_back(r);
        }
        CHECK(seen.size() > 3);
    }
}

// Every setting has a text for the mouse, also on its label and while it is greyed out.
static void explained(HWND dlg) {
    static std::vector<HWND> tips;
    tips.clear();
    EnumThreadWindows(GetCurrentThreadId(), [](HWND w, LPARAM) { wchar_t c[32]; if (GetClassNameW(w, c, 32) && !wcscmp(c, TOOLTIPS_CLASSW)) tips.push_back(w); return TRUE; }, 0);
    HWND tabs = FindWindowExW(dlg, nullptr, WC_TABCONTROLW, nullptr);
    int told = 0, off = 0;
    for (int t = 0; t < 5; t++) {
        TabCtrl_SetCurSel(tabs, t);
        NMHDR n = {tabs, (UINT_PTR)GetDlgCtrlID(tabs), (UINT)TCN_SELCHANGE};
        SendMessageW(dlg, WM_NOTIFY, n.idFrom, (LPARAM)&n);
        for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            const int id = GetDlgCtrlID(c);
            if (id < 1000 || id >= 1100 || !IsWindowVisible(c)) continue;
            RECT r;
            GetWindowRect(c, &r);
            wchar_t cls[32];
            GetClassNameW(c, cls, 32);
            const bool check = !wcscmp(cls, L"Button");
            auto text = [&](POINT p) {
                HWND under = WindowFromPoint(p);
                ScreenToClient(under, &p);
                for (HWND w : tips) {
                    wchar_t s[1000] = L"";
                    TTHITTESTINFOW h = {under, p, {TTTOOLINFOW_V1_SIZE}};
                    h.ti.lpszText = s;
                    if (!SendMessageW(w, TTM_HITTESTW, 0, (LPARAM)&h)) continue;
                    h.ti.lpszText = s, SendMessageW(w, TTM_GETTEXTW, 1000, (LPARAM)&h.ti);
                    if (wcslen(s) > 15) return true;
                }
                return false;
            };
            RECT label = {20, 0, 0, 0};
            MapDialogRect(dlg, &label), MapWindowPoints(dlg, nullptr, (POINT *)&label, 1);
            CHECK(text({(r.left + r.right) / 2, (r.top + r.bottom) / 2}) && (check || text({label.left, (r.top + r.bottom) / 2})));
            told++, off += !IsWindowEnabled(c);
        }
    }
    printf("%d settings explained, %d of them greyed out\n", told, off);
    CHECK(told > 40 && off >= 3);
}

static void picture(HWND dlg, const std::wstring &file) {
    RECT r;
    GetClientRect(dlg, &r);
    HDC dc = GetDC(dlg), mem = CreateCompatibleDC(dc);
    BITMAPINFO bi = {{sizeof bi.bmiHeader, r.right, r.bottom, 1, 32, BI_RGB}};
    void *px;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &px, nullptr, 0);
    SelectObject(mem, bmp);
    SendMessageW(dlg, WM_PRINT, (WPARAM)mem, PRF_CLIENT | PRF_ERASEBKGND);
    for (HWND c = GetWindow(GetWindow(dlg, GW_CHILD), GW_HWNDLAST); c; c = GetWindow(c, GW_HWNDPREV)) {  // the lowest first
        if (!IsWindowVisible(c)) continue;
        RECT q;
        GetWindowRect(c, &q), MapWindowPoints(nullptr, dlg, (POINT *)&q, 2);
        SetViewportOrgEx(mem, q.left, q.top, nullptr);
        SendMessageW(c, WM_PRINT, (WPARAM)mem, PRF_CLIENT | PRF_ERASEBKGND | PRF_NONCLIENT | PRF_CHILDREN);
    }
    GdiFlush();
    const DWORD size = (DWORD)(r.right * r.bottom * 4);
    BITMAPFILEHEADER h = {0x4D42, (DWORD)(sizeof h + sizeof bi.bmiHeader) + size, 0, 0, (DWORD)(sizeof h + sizeof bi.bmiHeader)};
    if (FILE *f = _wfopen(file.c_str(), L"wb")) fwrite(&h, sizeof h, 1, f), fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f), fwrite(px, size, 1, f), fclose(f);
}

// Opens a dialog of ours, and works it from another thread as a user would.
static void dialogTest(const wchar_t *title, const std::function<void()> &open, const std::function<void(HWND)> &use) {
    std::thread user([&] {
        HWND w = nullptr;
        for (int i = 0; i < 500 && !(w && IsWindowVisible(w)); i++) Sleep(10), w = FindWindowW(L"#32770", title);
        CHECK(w);
        if (w) Sleep(50), use(w);
    });
    open();
    user.join();
}

static void darkTest(const std::wstring &folder) {  // the window that asks for which modes; LOCALAPPDATA is a folder of the test's own by now
    DarkMaps m;
    m.camera = kEye, m.fixed.resize(320 * 240), m.w = 320, m.h = 240, std::fill_n(m.black[0], 4, (int16_t)1168);
    for (int f : {375, 60}) m.fps = f, CHECK(saveDark(m));
    m.bias = true, m.fps = 30, CHECK(saveDark(m));
    const DarkModes all = darkModes();
    DarkModes got;
    auto run = [&](const std::function<void(HWND)> &use) { dialogTest(L"Capture dark frames", [&] { got = chooseDark(nullptr, kEye, L"Camera 1", 320, 60); }, use); };
    auto press = [](HWND w, int id) { SendMessageW(w, WM_COMMAND, id, (LPARAM)GetDlgItem(w, id)); };
    auto ok = [&](HWND w) { CHECK(IsWindowEnabled(GetDlgItem(w, IDOK))), PostMessageW(w, WM_COMMAND, IDOK, 0); };
    auto saved = [](const DarkMode &d) { return d == DarkMode(320, 375) || d == DarkMode(320, 60); };
    run([&](HWND w) {
        if (folder.size()) picture(w, folder + L"\\dark.bmp");
        ok(w);  // as it opens: what is missing from 15 fps up
    });
    CHECK(got.size() == (size_t)std::count_if(all.begin(), all.end(), [&](auto &d) { return d.second >= 15 && !saved(d); }) && std::none_of(got.begin(), got.end(), saved));
    run([&](HWND w) { press(w, 202), ok(w); });  // All: the missing ones first
    CHECK(got.size() == all.size() && saved(got[got.size() - 1]) && saved(got[got.size() - 2]) && got[got.size() - 2] == DarkMode(320, 60));
    run([&](HWND w) { press(w, 204), ok(w); });  // This mode
    CHECK((got == DarkModes{{320, 60}}));
    run([&](HWND w) {  // None, then one by hand
        press(w, 205), CHECK(!IsWindowEnabled(GetDlgItem(w, IDOK)));
        SendMessageW(GetDlgItem(w, 101), BM_CLICK, 0, 0), ok(w);
    });
    CHECK((got == DarkModes{all[1]}));
    run([&](HWND w) { PostMessageW(w, WM_COMMAND, IDCANCEL, 0); });
    CHECK(got.empty());
    bool yes = true;
    dialogTest(L"Defaults", [&] { yes = theme::ask(nullptr, L"Defaults", L"Reset all settings?", L"This puts every setting of this camera back to its default, on all tabs: the picture and the sound.", L"&Reset"); },
               [&](HWND w) { if (folder.size()) picture(w, folder + L"\\ask.bmp"); PostMessageW(w, WM_COMMAND, IDCANCEL, 0); });
    CHECK(!yes);
    dialogTest(L"Defaults", [&] { yes = theme::ask(nullptr, L"Defaults", L"Reset?", L"All."); }, [&](HWND w) { PostMessageW(w, WM_COMMAND, IDOK, 0); });
    CHECK(yes);
}

// A tooltip as MonitorMage's: one thin edge all round, and the panel's own colour inside it.
static void tipLooks(HWND top, const std::wstring &file) {
    HWND tip = theme::tips(top);
    TTTOOLINFOW t = {TTTOOLINFOW_V1_SIZE, TTF_TRACK | TTF_ABSOLUTE, top, 1};
    t.lpszText = (LPWSTR)L"Takes a faint fixed pattern away.\nCover the lens first.";
    SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&t);
    SendMessageW(tip, TTM_TRACKPOSITION, 0, MAKELPARAM(-3900, 100)), SendMessageW(tip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&t);
    UpdateWindow(tip);
    RECT r;
    GetWindowRect(tip, &r);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HDC dc = GetDC(nullptr), mem = CreateCompatibleDC(dc);
    BITMAPINFO bi = {{sizeof bi.bmiHeader, w, h, 1, 32, BI_RGB}};
    uint32_t *px;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, nullptr, 0);
    HGDIOBJ was = SelectObject(mem, bmp);
    CHECK(PrintWindow(tip, mem, 0));
    GdiFlush();
    auto is = [&](int x, int y, COLORREF c) { return (px[(h - 1 - y) * w + x] & 0xFFFFFF) == RGB(GetBValue(c), GetGValue(c), GetRValue(c)); };
    CHECK(w > 60 && h > 20 && SendMessageW(tip, TTM_GETTIPBKCOLOR, 0, 0) == (LRESULT)theme::kSurface);
    if (theme::on()) {
        for (int x = w / 4; x < w * 3 / 4; x++) CHECK(is(x, 0, theme::kBorder) && is(x, 1, theme::kSurface));
        for (int y = h / 3; y < h * 2 / 3; y++) CHECK(is(0, y, theme::kBorder) && is(1, y, theme::kSurface));
    }
    if (!file.empty()) {
        const DWORD size = (DWORD)(w * h * 4);
        BITMAPFILEHEADER f = {0x4D42, (DWORD)(sizeof f + sizeof bi.bmiHeader) + size, 0, 0, (DWORD)(sizeof f + sizeof bi.bmiHeader)};
        if (FILE *o = _wfopen(file.c_str(), L"wb")) fwrite(&f, sizeof f, 1, o), fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, o), fwrite(px, size, 1, o), fclose(o);
    }
    SelectObject(mem, was), DeleteObject(bmp), DeleteDC(mem), ReleaseDC(nullptr, dc);
    DestroyWindow(tip);
}

int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    HKEY own;
    wchar_t name[64];
    swprintf_s(name, L"SOFTWARE\\PS3 Eye Camera panel test %lu", GetCurrentProcessId());
    if (RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &own, nullptr)) return 1;
    // Both roots: saves also go to the shared copy in HKLM.
    if (RegOverridePredefKey(HKEY_LOCAL_MACHINE, own) || RegOverridePredefKey(HKEY_CURRENT_USER, own)) return 1;
    WNDCLASSW wc = {0, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"paneltest"};
    RegisterClassW(&wc);
    HWND top = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"paneltest", L"", WS_POPUP, -4000, 0, 2000, 2400, nullptr, nullptr, wc.hInstance, nullptr);
    Settings start;
    start.autoExposure = 0, start.whiteBalance = kWbManual, start.denoise = 1;  // so that most sliders can move
    saveSettings(start, kEye);
    panel.setCamera(nullptr, kEye);
    HWND dlg = CreateDialogParamW(wc.hInstance, MAKEINTRESOURCEW(IDD_APP_PANEL), top, proc, 0);
    ShowWindow(top, SW_SHOWNOACTIVATE);
    arranged(dlg, Panel::kColumn, Panel::kStackedHeight, true);
    explained(dlg);
    tipLooks(top, argc > 1 ? std::wstring(argv[1]) + L"\\tip.bmp" : L"");
    soundGraph();
    HWND second = CreateDialogParamW(wc.hInstance, MAKEINTRESOURCEW(IDD_APP_PANEL), top, wideProc, 0);
    arranged(second, Panel::kWidth, Panel::kHeight);
    DestroyWindow(second);
    // Every slider: its + and - move it by one and are its neighbours; both are found by where they are.
    std::vector<HWND> all;
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) all.push_back(c);
    auto click = [&](HWND b) { SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(b), BN_CLICKED), (LPARAM)b); };
    int sliders = 0;
    for (HWND c : all) {
        wchar_t cls[32];
        GetClassNameW(c, cls, 32);
        if (wcscmp(cls, TRACKBAR_CLASSW)) continue;
        const int id = GetDlgCtrlID(c);
        HWND less = GetDlgItem(dlg, id + 300), more = GetDlgItem(dlg, id + 400);
        RECT a, b, m;
        GetWindowRect(c, &a), GetWindowRect(less, &b), GetWindowRect(more, &m);
        CHECK(less && more && b.right <= a.left + 1 && m.left >= a.right - 1 && b.top == a.top);
        CHECK(IsWindowEnabled(c) == IsWindowEnabled(less) && IsWindowEnabled(c) == IsWindowEnabled(more));
        sliders++;
        if (!IsWindowEnabled(c)) continue;
        const int lo = (int)SendMessageW(c, TBM_GETRANGEMIN, 0, 0), hi = (int)SendMessageW(c, TBM_GETRANGEMAX, 0, 0), was = (int)SendMessageW(c, TBM_GETPOS, 0, 0);
        auto pos = [&] { return (int)SendMessageW(c, TBM_GETPOS, 0, 0); };
        const Settings before = loadSettings(kEye);
        click(more), CHECK(pos() == (was < hi ? was + 1 : hi) && (was == hi || loadSettings(kEye) != before));
        click(less), CHECK(pos() == (was < hi ? was : hi - 1));
        SendMessageW(c, TBM_SETPOS, TRUE, lo), click(less), CHECK(pos() == lo);  // stops at the end
        SendMessageW(c, TBM_SETPOS, TRUE, was), SendMessageW(dlg, WM_HSCROLL, TB_ENDTRACK, (LPARAM)c);
        // A right click and a double click put it back to its default, which it had; one click doesn't.
        const int away = was == hi ? lo : hi;
        const LPARAM at = MAKELPARAM(away == hi ? a.right - a.left - 1 : 0, (a.bottom - a.top) / 2);
        for (int twice = 0; twice < 2; twice++) {
            SendMessageW(c, TBM_SETPOS, TRUE, away), SendMessageW(dlg, WM_HSCROLL, TB_ENDTRACK, (LPARAM)c);
            if (twice) SendMessageW(c, WM_LBUTTONDOWN, MK_LBUTTON, at), SendMessageW(c, WM_LBUTTONUP, 0, at), CHECK(pos() == away), SendMessageW(c, WM_LBUTTONDOWN, MK_LBUTTON, at), SendMessageW(c, WM_LBUTTONUP, 0, at);
            else SendMessageW(c, WM_RBUTTONDOWN, MK_RBUTTON, at), SendMessageW(c, WM_RBUTTONUP, 0, at);
            CHECK(pos() == was && loadSettings(kEye) == before);
        }
    }
    printf("%d sliders\n", sliders);
    CHECK(sliders >= 20);
    // The adjustments, linked, reset by their button; and what the Picture tab shows.
    auto slider = [&](const wchar_t *label) {  // the control next to its label in the order they were made
        for (size_t i = 0; i < all.size(); i++) {
            wchar_t t[64], cls[32];
            GetWindowTextW(all[i], t, 64);
            if (!wcscmp(t, label))
                for (size_t k : {i - 1, i + 1})
                    if (k < all.size() && GetClassNameW(all[k], cls, 32) && !wcscmp(cls, TRACKBAR_CLASSW)) return all[k];
        }
        return (HWND)nullptr;
    };
    auto set = [&](const wchar_t *label, int v) { HWND c = slider(label); SendMessageW(c, TBM_SETPOS, TRUE, v), SendMessageW(dlg, WM_HSCROLL, TB_ENDTRACK, (LPARAM)c); };
    HWND reset = nullptr;
    for (HWND c : all) { wchar_t t[64]; GetWindowTextW(c, t, 64); if (!wcscmp(t, L"Reset adjustments")) reset = c; }
    click(reset);
    set(L"Contrast", 130);
    Settings s = loadSettings(kEye);
    CHECK(s.contrast == 130 && s.shadows == -30 && s.highlights == 30 && SendMessageW(slider(L"Shadows"), TBM_GETPOS, 0, 0) == -30);
    set(L"Highlights", 10), s = loadSettings(kEye);
    CHECK(s.highlights == 10 && s.shadows == -30 && s.contrast == 120 && s.pivot < 50);
    set(L"Warmth", 20);
    // The exposure slider ends at what the mode can do, and what was set for a slower one is kept. Two exposures that don't take turns: grey, but on.
    set(L"Exposure", 480);
    Camera::Live now = {300, 0, 128, 128, 128};
    panel.live(dlg, now, 276);
    CHECK(SendMessageW(slider(L"Exposure"), TBM_GETPOS, 0, 0) == 276 && SendMessageW(slider(L"Exposure"), TBM_GETRANGEMAX, 0, 0) == 276 && loadSettings(kEye).exposure == 480);
    panel.live(dlg, now, 508), CHECK(SendMessageW(slider(L"Exposure"), TBM_GETPOS, 0, 0) == 480);
    HWND two = nullptr;
    for (HWND c : all) { wchar_t t[64]; GetWindowTextW(c, t, 64); if (!wcsncmp(t, L"Two exposures", 13)) two = c; }
    SendMessageW(two, BM_SETCHECK, BST_CHECKED, 0), click(two);
    const auto grey = [&] { return GetPropW(two, L"PS3EyeIdle") != nullptr; };
    now.turn = Camera::kLong, panel.live(dlg, now, 508), CHECK(!grey());
    now.turn = Camera::kNoTurn, panel.live(dlg, now, 508), CHECK(!grey());
    Sleep(1600), panel.live(dlg, now, 508), CHECK(grey() && IsWindowEnabled(two) && SendMessageW(two, BM_GETCHECK, 0, 0) == BST_CHECKED);
    // Compression shows on and locked where nothing else works. Neither that nor another change meanwhile is saved as the user's choice.
    HWND less = nullptr;
    for (HWND c : all) { wchar_t t[64]; GetWindowTextW(c, t, 64); if (!wcsncmp(t, L"Less USB data", 13)) less = c; }
    const auto ticked = [&] { return SendMessageW(less, BM_GETCHECK, 0, 0) == BST_CHECKED; };
    CHECK(less && !ticked() && IsWindowEnabled(less));
    panel.live(dlg, now, 508, true), CHECK(ticked() && !IsWindowEnabled(less));
    set(L"Warmth", 15), CHECK(ticked() && !loadSettings(kEye).compress);
    panel.live(dlg, now, 508, false), CHECK(!ticked() && IsWindowEnabled(less));
    set(L"Warmth", 20);
    panel.warn(Panel::kSoundTab, true);  // for the pictures
    // Levels: by hand; on automatic the sliders show what was found and are off, and by hand again they keep it.
    set(L"Black point", 30), set(L"White point", 210), s = loadSettings(kEye);
    CHECK(s.blackPoint == 30 && s.whitePoint == 210 && !s.autoLevels);
    HWND automatic = nullptr;
    for (HWND c : all) { wchar_t t[64]; GetWindowTextW(c, t, 64); if (!wcsncmp(t, L"Automatic levels", 16)) automatic = c; }
    SendMessageW(automatic, BM_SETCHECK, BST_CHECKED, 0), click(automatic);
    panel.levels(dlg, 44, 190);
    CHECK(loadSettings(kEye).autoLevels && loadSettings(kEye).blackPoint == 30 && !IsWindowEnabled(slider(L"Black point")) && SendMessageW(slider(L"White point"), TBM_GETPOS, 0, 0) == 190);
    SendMessageW(automatic, BM_SETCHECK, BST_UNCHECKED, 0), click(automatic), s = loadSettings(kEye);
    CHECK(!s.autoLevels && s.blackPoint == 44 && s.whitePoint == 190 && IsWindowEnabled(slider(L"Black point")));
    Scope sc;
    for (int c = 0; c < 3; c++) for (int i = 0; i < 256; i++) sc.n[c][i] = (uint32_t)(4000 * exp(-pow((i - 90 - 25 * c) / 45.0, 2)));
    panel.scope(dlg, sc);
    if (argc > 1) {
        HWND tabs = FindWindowExW(dlg, nullptr, WC_TABCONTROLW, nullptr);
        for (int t = 0; t < TabCtrl_GetItemCount(tabs); t++) {
            TabCtrl_SetCurSel(tabs, t);
            NMHDR n = {tabs, (UINT_PTR)GetDlgCtrlID(tabs), (UINT)TCN_SELCHANGE};
            SendMessageW(dlg, WM_NOTIFY, n.idFrom, (LPARAM)&n);
            UpdateWindow(dlg);
            picture(dlg, std::wstring(argv[1]) + L"\\tab" + std::to_wstring(t) + L".bmp");
        }
    }
    click(reset), s = loadSettings(kEye);
    CHECK(s.contrast == 100 && s.shadows == 0 && s.highlights == 0 && s.warmth == 0 && s.pivot == 50 && s.blackPoint == 0 && s.whitePoint == 255 && s.tone == 100 && s.whiteBalance == kWbManual);
    // Another camera: its own settings, and changes to them leave the first one's alone.
    set(L"Warmth", 20), s = loadSettings(kEye);
    panel.setCamera(dlg, L"6&bb&2&0000");
    CHECK(s.warmth == 20 && SendMessageW(slider(L"Warmth"), TBM_GETPOS, 0, 0) == 0);
    set(L"Warmth", -7), CHECK(loadSettings(kEye) == s && panel.settings().warmth == -7);
    panel.setCamera(dlg, kEye), CHECK(SendMessageW(slider(L"Warmth"), TBM_GETPOS, 0, 0) == 20);
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring own2 = std::wstring(temp) + L"ps3eye-paneltest-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(own2.c_str(), nullptr);
    for (const wchar_t *v : {L"LOCALAPPDATA", L"ProgramData", L"ALLUSERSPROFILE"}) SetEnvironmentVariableW(v, own2.c_str());
    darkTest(argc > 1 ? argv[1] : L"");
    for (int f : {375, 60}) DeleteFileW((own2 + L"\\PS3 Eye Camera\\dark\\dark5-" + kEye + L"-320-" + std::to_wstring(f) + (f == 375 ? L"b.bin" : L".bin")).c_str());
    DeleteFileW((own2 + L"\\PS3 Eye Camera\\dark\\bias5-" + kEye + L"-320-30.bin").c_str());
    for (const wchar_t *d : {L"\\PS3 Eye Camera\\dark", L"\\PS3 Eye Camera", L""}) RemoveDirectoryW((own2 + d).c_str());
    DestroyWindow(top);
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr), RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
    RegCloseKey(own);
    RegDeleteTreeW(HKEY_CURRENT_USER, name);
    printf(bad ? "%d checks failed\n" : "all checks passed\n", bad);
    return bad != 0;
}
