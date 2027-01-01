#include "darkwindow.h"
#include "ps3eye.h"
#include "settings.h"
#include "theme.h"
#include <math.h>
#include <algorithm>

namespace ps3eye {
namespace {

enum { ID_FIRST = 100, ID_SELECT = 200, ID_SUM = 300 };

struct Window {
    std::wstring camera, name;
    DarkMode now;
    DarkModes all, picked;
    std::vector<DarkState> state;  // of each of `all`
};

HWND add(HWND dlg, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
    RECT r = {x, y, x + w, y + h};
    MapDialogRect(dlg, &r);
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, r.left, r.top, r.right - r.left, r.bottom - r.top, dlg, (HMENU)(INT_PTR)id, nullptr, nullptr);
    SendMessageW(c, WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), FALSE);
    theme::control(c);
    return c;
}

// Every rate that uses these dark frames, by what it really gives, and how things stand.
std::wstring rowText(const DarkMode &m, DarkState s) {
    std::wstring t;
    for (int f : Camera::rates(m.first)) if (darkRate(m.first, f) == m.second) {
        wchar_t one[24];
        swprintf_s(one, L"%s%g", t.empty() ? L"" : L", ", round(Camera::exactRate(m.first, f) * 10) / 10);
        t += one;
    }
    return t + L" fps\t" + (s == kDarkSaved ? L"saved" : s == kDarkDamaged ? L"damaged" : s == kDarkBias ? L"bias only" : L"missing");
}

void sum(HWND dlg, Window &w) {
    w.picked.clear();
    int lacking = 0;
    for (size_t i = 0; i < w.all.size(); i++)
        if (IsDlgButtonChecked(dlg, ID_FIRST + (int)i)) w.picked.push_back(w.all[i]), lacking += w.state[i] != kDarkSaved;
    const int n = (int)w.picked.size();
    const double s = darkSeconds(w.picked);
    wchar_t t[200];
    if (!n) wcscpy_s(t, std::count(w.state.begin(), w.state.end(), kDarkSaved) == (int)w.all.size() ? L"Nothing is missing. Tick the ones to capture again." : L"Tick the ones to capture.");
    else {
        swprintf_s(t, s < 90 ? L"%d mode%s, about %.0f seconds." : L"%d mode%s, about %.0f minutes.", n, n == 1 ? L"" : L"s", s < 90 ? ceil(s / 10) * 10 : ceil(s / 60));
        if (lacking && lacking < n) wcscat_s(t, L" The ones you don't have come first.");
    }
    SetDlgItemTextW(dlg, ID_SUM, t);
    EnableWindow(GetDlgItem(dlg, IDOK), n > 0);
}

// The buttons above the list: each ticks what it says and nothing else.
const wchar_t *const kSelect[] = {L"&Missing", L"M&issing, 15 fps and up", L"&All", L"All, 1&5 fps and up", L"&This mode", L"&None"};
enum { kLacking, kLackingFast, kAll, kAllFast, kThis, kNothing };
void select(HWND dlg, Window &w, int how) {
    for (size_t i = 0; i < w.all.size(); i++) {
        const bool lacks = w.state[i] != kDarkSaved, fast = w.all[i].second >= 15;
        CheckDlgButton(dlg, ID_FIRST + (int)i, how == kLacking ? lacks : how == kLackingFast ? lacks && fast : how == kAll || (how == kAllFast && fast) || (how == kThis && w.all[i] == w.now));
    }
    sum(dlg, w);
}

INT_PTR CALLBACK proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) SetWindowLongPtrW(dlg, DWLP_USER, lp);
    Window *w = (Window *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        theme::window(dlg), theme::frame(dlg);
        add(dlg, L"STATIC", (L"Cover the lens of " + w->name + L" so that no light gets in, for example with a cap of foil under a cloth. Meanwhile its settings are locked and "
                             L"apps can't use it. Each mode is saved as soon as it is done, so you can stop at any time.\n"
                             L"The same dark frames serve normal and compressed video.").c_str(), SS_NOPREFIX, 7, 7, 326, 40, -1);
        const int wide[] = {42, 82, 24, 74, 50, 34};
        for (int i = 0, x = 7; i < (int)_countof(wide); x += wide[i++] + 4) add(dlg, L"BUTTON", kSelect[i], BS_PUSHBUTTON | WS_TABSTOP, x, 50, wide[i], 14, ID_SELECT + i);
        add(dlg, L"STATIC", L"640 \u00d7 480, 400 and 360", SS_NOPREFIX, 7, 71, 108, 10, -1);
        add(dlg, L"STATIC", L"320 \u00d7 240", SS_NOPREFIX, 121, 71, 210, 10, -1);
        const int few = (int)std::count_if(w->all.begin(), w->all.end(), [](auto &m) { return m.first == 320; }), large = (int)w->all.size() - few;
        for (int i = 0; i < (int)w->all.size(); i++) {
            const int k = i - large, half = (few + 1) / 2, column = k < 0 ? 0 : 1 + k / half, row = k < 0 ? i : k % half;
            add(dlg, L"BUTTON", rowText(w->all[i], w->state[i]).c_str(), BS_AUTOCHECKBOX | WS_TABSTOP, 7 + column * 114, 84 + row * 11, 102, 10, ID_FIRST + i);
        }
        const int end = 84 + (std::max)(large, (few + 1) / 2) * 11 + 6;
        add(dlg, L"STATIC", L"", SS_NOPREFIX, 7, end + 3, 214, 10, ID_SUM);
        add(dlg, L"BUTTON", L"&Start", BS_DEFPUSHBUTTON | WS_TABSTOP, 229, end, 50, 14, IDOK);
        add(dlg, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 283, end, 50, 14, IDCANCEL);
        theme::fit(dlg, 340, end + 21);
        select(dlg, *w, kLackingFast);
        return TRUE;
    }
    if (msg != WM_COMMAND || !w) return FALSE;
    const int id = LOWORD(wp);
    if (id >= ID_FIRST && id < ID_FIRST + (int)w->all.size()) sum(dlg, *w);
    else if (id >= ID_SELECT && id < ID_SELECT + (int)_countof(kSelect)) select(dlg, *w, id - ID_SELECT);
    else if (id == IDOK || id == IDCANCEL) EndDialog(dlg, id);
    else return FALSE;
    return TRUE;
}

} // namespace

DarkModes chooseDark(HWND parent, const std::wstring &camera, const std::wstring &name, int width, int fps) {
    Window w = {camera, name, darkMode(width, fps), darkModes()};
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));  // every file is read, so a damaged one is known
    for (auto &m : w.all) w.state.push_back(darkState(camera, m.first, m.second));
    SetCursor(old);
    if (theme::dialog(parent, L"Capture dark frames", proc, (LPARAM)&w) != IDOK) return {};
    darkOrder(camera, w.picked, w.now);
    return w.picked;
}

} // namespace ps3eye
