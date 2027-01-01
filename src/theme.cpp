#define ISOLATION_AWARE_ENABLED 1
#include "theme.h"
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <string>
#include <vector>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")

namespace ps3eye {
namespace theme {
namespace {

int px(HWND w, int v) { return MulDiv(v, GetDpiForWindow(w), 96); }

void box(HDC dc, const RECT &r, COLORREF fill, COLORREF edge, int radius) {
    SelectObject(dc, GetStockObject(DC_BRUSH)), SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill), SetDCPenColor(dc, edge);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 2 * radius, 2 * radius);
}

void stroke(HDC dc, COLORREF c, int width, std::initializer_list<POINT> p) {
    HPEN pen = CreatePen(PS_SOLID, width, c);
    HGDIOBJ old = SelectObject(dc, pen);
    Polyline(dc, p.begin(), (int)p.size());
    SelectObject(dc, old), DeleteObject(pen);
}

const wchar_t *const kGlyph = L"PS3EyeGlyph", *const kBarTabs = L"PS3EyeBarTabs", *const kIdle = L"PS3EyeIdle";
const int kBar = 36;
constexpr COLORREF kWarning = RGB(255, 207, 69);  // MonitorMage's sun
enum { ID_MINIMISE = 40001, ID_MAXIMISE, ID_CLOSE };  // the bar's own buttons
const wchar_t *const kColour[] = {L"PS3EyeFrom", L"PS3EyeMiddle", L"PS3EyeTo"};
COLORREF colourAt(HWND slider, double at) {  // 0..1 along the track
    COLORREF c[3];
    for (int i = 0; i < 3; i++) c[i] = (COLORREF)((UINT_PTR)GetPropW(slider, kColour[i]) - 1);
    const int i = at < 0.5 ? 0 : 1;
    const double t = at * 2 - i;
    auto mix = [&](int shift) { return (int)((c[i] >> shift & 255) * (1 - t) + (c[i + 1] >> shift & 255) * t + 0.5); };
    return RGB(mix(0), mix(8), mix(16));
}

void drawSlider(HWND w, HDC dc, bool enabled) {
    RECT track, thumb;
    SendMessageW(w, TBM_GETCHANNELRECT, 0, (LPARAM)&track);
    SendMessageW(w, TBM_GETTHUMBRECT, 0, (LPARAM)&thumb);
    const bool coloured = enabled && GetPropW(w, kColour[0]);
    const int mid = (thumb.top + thumb.bottom) / 2, half = px(w, 2), centre = (thumb.left + thumb.right) / 2, span = (std::max)(1L, track.right - track.left - 1);
    RECT t = {track.left, mid - half, track.right, mid + half};
    box(dc, t, enabled ? kBorder : kSurface, enabled ? kBorder : kSurface, half);
    COLORREF ink = enabled ? kAccent : kBorder;
    if (coloured) {
        for (int x = t.left + 1; x < t.right - 1; x++) {
            const RECT col = {x, t.top, x + 1, t.bottom};
            SetDCBrushColor(dc, colourAt(w, (x - t.left) / (double)span));
            FillRect(dc, &col, (HBRUSH)GetStockObject(DC_BRUSH));
        }
        ink = colourAt(w, (std::min)((std::max)((centre - t.left) / (double)span, 0.0), 1.0));
    }
    box(dc, thumb, ink, coloured ? kText : ink, px(w, 3));
}

// A thin outline as MonitorMage's icons: drawn four times as large and scaled down, so that its slopes are smooth.
void drawWarning(HWND w, HDC dc, int x, int y, int size, COLORREF back) {
    const int n = 4, all = size * n;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, all, all);
    HGDIOBJ had = SelectObject(mem, bmp);
    const RECT r = {0, 0, all, all};
    SetDCBrushColor(mem, back), FillRect(mem, &r, (HBRUSH)GetStockObject(DC_BRUSH));
    const LOGBRUSH ink = {BS_SOLID, kWarning, 0};
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, n * px(w, 5) / 4, &ink, 0, nullptr);
    HGDIOBJ old = SelectObject(mem, pen);
    SelectObject(mem, GetStockObject(NULL_BRUSH));
    auto at = [&](double u) { return (LONG)(u * all / 14 + 0.5); };  // on a grid of 14
    const POINT sign[] = {{at(7), at(1.4)}, {at(13.1), at(12.4)}, {at(0.9), at(12.4)}}, stem[] = {{at(7), at(5.4)}, {at(7), at(8.4)}}, dot[] = {{at(7), at(10.4)}, {at(7), at(10.45)}};
    Polygon(mem, sign, 3), Polyline(mem, stem, 2), Polyline(mem, dot, 2);
    SetStretchBltMode(dc, HALFTONE), SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchBlt(dc, x, y, size, size, mem, 0, 0, all, all, SRCCOPY);
    SelectObject(mem, old), SelectObject(mem, had);
    DeleteObject(pen), DeleteObject(bmp), DeleteDC(mem);
}

void drawTabs(HWND w, HDC dc, const RECT &all) {
    const int selected = TabCtrl_GetCurSel(w), n = TabCtrl_GetItemCount(w);
    const bool browser = GetPropW(w, kBarTabs);
    RECT r = {};
    for (int i = 0; i < n; i++) {
        wchar_t text[64] = L"";
        TCITEMW it = {TCIF_TEXT | TCIF_PARAM};
        it.pszText = text, it.cchTextMax = 64;
        SendMessageW(w, TCM_GETITEMW, i, (LPARAM)&it);
        SendMessageW(w, TCM_GETITEMRECT, i, (LPARAM)&r);
        if (browser && i == selected) {  // on its own, round at all corners, as in Firefox
            const RECT b = {r.left + px(w, 2), r.top, r.right - px(w, 2), r.bottom};
            box(dc, b, kSurface, kBorder, px(w, 6));
        }
        SetTextColor(dc, i == selected ? kText : kMuted);
        DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (it.lParam) {  // warn() left room for it before the name
            SIZE s;
            GetTextExtentPoint32W(dc, text, (int)wcslen(text), &s);
            const int size = px(w, 14), x = (std::max)((r.left + r.right - s.cx) / 2, r.left + px(w, 3)), y = (r.top + r.bottom - size) / 2;
            drawWarning(w, dc, x, y, size, browser && i == selected ? kSurface : kBack);
        }
        if (i == selected && !browser) {
            const RECT line = {r.left, r.bottom - px(w, 2), r.right, r.bottom};
            SetDCBrushColor(dc, kAccent), FillRect(dc, &line, (HBRUSH)GetStockObject(DC_BRUSH));
        }
    }
    if (browser) return;
    const RECT under = {all.left, r.bottom, all.right, r.bottom + 1};
    SetDCBrushColor(dc, kBorder), FillRect(dc, &under, (HBRUSH)GetStockObject(DC_BRUSH));
}

void draw(HWND w, HDC dc, RECT r) {
    FillRect(dc, &r, backBrush());
    wchar_t cls[32], text[200];
    GetClassNameW(w, cls, 32), GetWindowTextW(w, text, 200);
    const bool enabled = IsWindowEnabled(w) && !GetPropW(w, kIdle), hides = SendMessageW(w, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS, focused = GetFocus() == w && !hides;
    const COLORREF ink = enabled ? kText : kBorder;
    SelectObject(dc, (HFONT)SendMessageW(w, WM_GETFONT, 0, 0));
    SetBkMode(dc, TRANSPARENT), SetTextColor(dc, ink);
    RECT focus = r;
    if (!wcscmp(cls, TRACKBAR_CLASSW)) drawSlider(w, dc, enabled);
    else if (!wcscmp(cls, WC_TABCONTROLW)) {
        drawTabs(w, dc, r);
        SendMessageW(w, TCM_GETITEMRECT, TabCtrl_GetCurSel(w), (LPARAM)&focus);
        InflateRect(&focus, -px(w, 3), -px(w, 3));
    } else if (!_wcsicmp(cls, WC_COMBOBOXW)) {
        box(dc, r, enabled ? kSurface : kBack, focused ? kMuted : enabled ? kBorder : kSurface, px(w, 4));
        RECT t = {r.left + px(w, 7), r.top, r.right - px(w, 22), r.bottom};
        DrawTextW(dc, text, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        const int x = r.right - px(w, 12), y = (r.top + r.bottom) / 2, d = px(w, 4);
        stroke(dc, ink, px(w, 1), {{x - d, y - d / 2}, {x, y + d - d / 2}, {x + d + 1, y - d / 2 - 1}});
        InflateRect(&focus, -px(w, 3), -px(w, 3));
    } else if (!wcscmp(cls, UPDOWN_CLASSW)) {  // what scrolls tabs that don't fit
        const int half = r.right / 2, y = r.bottom / 2, d = px(w, 4);
        for (int i : {0, 1}) {
            const int x = i * half + half / 2, s = i ? 1 : -1;
            stroke(dc, ink, px(w, 1), {{x - s * d / 2, y - d}, {x + s * (d - d / 2), y}, {x - s * d / 2 - s, y + d + 1}});
        }
    } else {  // Button
        const LONG type = GetWindowLongW(w, GWL_STYLE) & BS_TYPEMASK;
        const LRESULT state = SendMessageW(w, BM_GETSTATE, 0, 0);
        const COLORREF edge = !enabled ? kSurface : state & BST_HOT ? kMuted : kBorder;
        if (type == BS_AUTOCHECKBOX) {
            const int size = px(w, 14), top = (r.bottom - size) / 2;
            const RECT b = {r.left, top, r.left + size, top + size};
            const bool on = state & BST_CHECKED;
            box(dc, b, on ? enabled ? kAccent : kBorder : enabled ? kSurface : kBack, on ? enabled ? kAccent : kBorder : enabled ? edge : kBorder, px(w, 3));
            if (on) stroke(dc, kBack, px(w, 2), {{b.left + px(w, 3), b.top + px(w, 7)}, {b.left + px(w, 6), b.top + px(w, 10)}, {b.left + px(w, 11), b.top + px(w, 4)}});
            focus.left = r.left += size + px(w, 6);
            wchar_t *after = wcschr(text, L'\t');  // a second column
            if (after) {
                *after++ = 0;
                RECT b2 = {r.left + px(w, 84), r.top, r.right, r.bottom};
                SetTextColor(dc, enabled ? kMuted : kBorder);
                DrawTextW(dc, after, -1, &b2, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
                SetTextColor(dc, ink);
            }
            DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        } else if (const wchar_t glyph = (wchar_t)(UINT_PTR)GetPropW(w, kGlyph)) {  // in the title bar: drawn, no font needed
            const bool close = glyph == 'x', hot = state & (BST_HOT | BST_PUSHED);
            if (hot) box(dc, r, close ? kClose : state & BST_PUSHED ? kPressed : kSurface, close ? kClose : state & BST_PUSHED ? kPressed : kSurface, px(w, 4));
            const COLORREF c = close && !hot ? kClose : kText;
            const int x = r.right / 2, y = r.bottom / 2, a = px(w, 5), one = px(w, 1);
            switch (glyph) {
            case 'x': stroke(dc, c, one, {{x - a, y - a}, {x + a + 1, y + a + 1}}), stroke(dc, c, one, {{x + a, y - a}, {x - a - 1, y + a + 1}}); break;
            case '-': stroke(dc, c, one, {{x - a, y + px(w, 3)}, {x + a + 1, y + px(w, 3)}}); break;
            case '+':  // maximise, or two windows: back to a smaller one
                if (IsZoomed(GetParent(w))) {
                    const int b = px(w, 2);
                    stroke(dc, c, one, {{x - a, y - a + b}, {x + a - b, y - a + b}, {x + a - b, y + a}, {x - a, y + a}, {x - a, y - a + b}});
                    stroke(dc, c, one, {{x - a + b, y - a + b}, {x - a + b, y - a}, {x + a, y - a}, {x + a, y + a - b}, {x + a - b, y + a - b}});
                } else stroke(dc, c, one, {{x - a, y - a}, {x + a, y - a}, {x + a, y + a}, {x - a, y + a}, {x - a, y - a}});
                break;
            case 'c':  // copy: two sheets
                stroke(dc, c, one, {{x - px(w, 2), y - px(w, 3)}, {x + px(w, 6), y - px(w, 3)}, {x + px(w, 6), y + px(w, 7)}, {x - px(w, 2), y + px(w, 7)}, {x - px(w, 2), y - px(w, 3)}});
                stroke(dc, c, one, {{x - px(w, 2), y + px(w, 3)}, {x - px(w, 6), y + px(w, 3)}, {x - px(w, 6), y - px(w, 7)}, {x + px(w, 2), y - px(w, 7)}, {x + px(w, 2), y - px(w, 3)}});
                break;
            default:  // full screen: four corners
                for (int sx : {-1, 1}) for (int sy : {-1, 1}) {
                    const int cx = x + sx * px(w, 7), cy = y + sy * px(w, 5), l = px(w, 4);
                    stroke(dc, c, one, {{cx - sx * l, cy}, {cx, cy}, {cx, cy + (-sy) * l}});
                }
            }
            InflateRect(&focus, -px(w, 3), -px(w, 3));
        } else {
            box(dc, r, state & BST_PUSHED ? kPressed : enabled ? kSurface : kBack, edge, px(w, 4));
            DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
            InflateRect(&focus, -px(w, 3), -px(w, 3));
        }
    }
    if (focused) SetTextColor(dc, kText), SetBkColor(dc, kBack), DrawFocusRect(dc, &focus);
}

void paint(HWND w, HDC to) {  // through a bitmap, so nothing flickers
    RECT r;
    GetClientRect(w, &r);
    HDC dc = CreateCompatibleDC(to);
    HBITMAP bmp = CreateCompatibleBitmap(to, (std::max)(r.right, 1L), (std::max)(r.bottom, 1L));
    const int saved = SaveDC(dc);
    SelectObject(dc, bmp);
    draw(w, dc, r);
    BitBlt(to, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    RestoreDC(dc, saved), DeleteObject(bmp), DeleteDC(dc);
}

LRESULT CALLBACK controlProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        paint(w, BeginPaint(w, &ps));
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: paint(w, (HDC)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case CB_SETCURSEL: case TCM_SETCURSEL: case WM_UPDATEUISTATE: {
        const LRESULT r = DefSubclassProc(w, msg, wp, lp);
        InvalidateRect(w, nullptr, FALSE);
        return r;
    }
    case WM_PARENTNOTIFY: if (LOWORD(wp) == WM_CREATE) control((HWND)lp); break;  // a tab row's arrows
    case WM_MOUSEWHEEL:
        if (HWND arrows = GetPropW(w, kBarTabs) ? FindWindowExW(w, nullptr, UPDOWN_CLASSW, nullptr) : nullptr) {
            const int at = (int)SendMessageW(arrows, UDM_GETPOS32, 0, 0) + (GET_WHEEL_DELTA_WPARAM(wp) < 0 ? 1 : -1);
            SendMessageW(arrows, UDM_SETPOS32, 0, at);  // keeps it in range
            SendMessageW(w, WM_HSCROLL, MAKEWPARAM(SB_THUMBPOSITION, SendMessageW(arrows, UDM_GETPOS32, 0, 0)), (LPARAM)arrows);
            return 0;
        }
        break;
    case WM_NCDESTROY:
        for (auto p : kColour) RemovePropW(w, p);
        RemovePropW(w, kGlyph), RemovePropW(w, kBarTabs), RemovePropW(w, kIdle);
        RemoveWindowSubclass(w, controlProc, 1);
    }
    return DefSubclassProc(w, msg, wp, lp);
}

LRESULT CALLBACK windowProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(w, &r);
        FillRect((HDC)wp, &r, backBrush());
        return 1;
    }
    case WM_CTLCOLORDLG: return (LRESULT)backBrush();
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: case WM_CTLCOLORLISTBOX: case WM_CTLCOLOREDIT: {
        const bool list = msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLOREDIT;
        static const HBRUSH surface = CreateSolidBrush(kSurface);
        SetTextColor((HDC)wp, IsWindowEnabled((HWND)lp) ? kText : kBorder);
        SetBkColor((HDC)wp, list ? kSurface : kBack);
        return (LRESULT)(list ? surface : backBrush());
    }
    case WM_NOTIFY: {  // buttons also draw themselves outside WM_PAINT, for instance when pressed; it all comes by here
        auto *d = (NMCUSTOMDRAW *)lp;
        wchar_t cls[32];
        if (d->hdr.code != NM_CUSTOMDRAW || d->dwDrawStage != CDDS_PREPAINT || !GetClassNameW(d->hdr.hwndFrom, cls, 32) || wcscmp(cls, L"Button")) break;
        paint(d->hdr.hwndFrom, d->hdc);
        return CDRF_SKIPDEFAULT;
    }
    case WM_NCDESTROY: RemoveWindowSubclass(w, windowProc, 1);
    }
    return DefSubclassProc(w, msg, wp, lp);
}

} // namespace

bool on() {
    static const bool contrast = [] {
        HIGHCONTRASTW h = {sizeof h};
        return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof h, &h, 0) && h.dwFlags & HCF_HIGHCONTRASTON;
    }();
    return !contrast;
}

HBRUSH backBrush() {
    static const HBRUSH b = on() ? CreateSolidBrush(kBack) : GetSysColorBrush(COLOR_BTNFACE);
    return b;
}

void window(HWND w) { if (on()) SetWindowSubclass(w, windowProc, 1, 0); }

void control(HWND w) {
    wchar_t cls[32] = L"";
    GetClassNameW(w, cls, 32);
    if (!on()) return;
    if (!_wcsicmp(cls, L"SysLink")) {  // links in the text's colour, underlined: Windows' blue is hard to read on dark
        LITEM it = {LIF_ITEMINDEX | LIF_STATE};
        it.state = it.stateMask = LIS_DEFAULTCOLORS;
        for (it.iLink = 0; SendMessageW(w, LM_SETITEM, 0, (LPARAM)&it); it.iLink++) {}
    }
    for (const wchar_t *own : {L"Button", TRACKBAR_CLASSW, WC_COMBOBOXW, WC_TABCONTROLW, UPDOWN_CLASSW}) if (!_wcsicmp(cls, own)) SetWindowSubclass(w, controlProc, 1, 0);
}

void frame(HWND top) {
    const BOOL dark = TRUE;
    if (on()) DwmSetWindowAttribute(top, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);  // no effect before Windows 10 2004
}

INT_PTR dialog(HWND parent, const wchar_t *title, DLGPROC proc, LPARAM lp) {
    struct { DLGTEMPLATE t; WORD menu, cls, title, points; wchar_t font[12]; } d = {{DS_SETFONT | DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 0, 0, 100, 50}, 0, 0, 0, 9, L"Bahnschrift"};
    struct Start { const wchar_t *title; DLGPROC proc; LPARAM lp; } s = {title, proc, lp};
    return DialogBoxIndirectParamW(nullptr, &d.t, parent, [](HWND w, UINT msg, WPARAM wp, LPARAM lp) -> INT_PTR {
        if (msg != WM_INITDIALOG) return FALSE;
        const Start &s = *(Start *)lp;
        SetWindowTextW(w, s.title);
        SetWindowLongPtrW(w, DWLP_DLGPROC, (LONG_PTR)s.proc);
        return s.proc(w, msg, wp, s.lp);
    }, (LPARAM)&s);
}

void fit(HWND w, int width, int height) {
    RECT r = {0, 0, width, height}, p;
    MapDialogRect(w, &r);
    AdjustWindowRectExForDpi(&r, GetWindowLongW(w, GWL_STYLE), FALSE, GetWindowLongW(w, GWL_EXSTYLE), GetDpiForWindow(w));
    HWND over = GetWindow(w, GW_OWNER);
    MONITORINFO m = {sizeof m};
    GetMonitorInfoW(MonitorFromWindow(over ? over : w, MONITOR_DEFAULTTONEAREST), &m);
    if (!over || IsIconic(over) || !GetWindowRect(over, &p)) p = m.rcWork;
    const int wide = r.right - r.left, high = r.bottom - r.top;
    const int x = (std::max)(m.rcWork.left, (std::min)((p.left + p.right - wide) / 2, m.rcWork.right - wide)), y = (std::max)(m.rcWork.top, (std::min)((p.top + p.bottom - high) / 2, m.rcWork.bottom - high));
    SetWindowPos(w, nullptr, x, y, wide, high, SWP_NOZORDER | SWP_NOACTIVATE);
}

namespace { struct Question { const wchar_t *heading, *text, *yes; HFONT font; }; }
static INT_PTR CALLBACK askProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) return EndDialog(w, LOWORD(wp));
    if (msg != WM_INITDIALOG) return FALSE;
    Question &q = *(Question *)lp;
    window(w), frame(w);
    HFONT font = (HFONT)SendMessageW(w, WM_GETFONT, 0, 0);
    LOGFONTW f;
    GetObjectW(font, sizeof f, &f);
    f.lfHeight = f.lfHeight * 4 / 3;
    q.font = CreateFontIndirectW(&f);
    RECT unit = {7, 7, 260, 8};  // the margins, the width of the text, and what a height is measured by
    MapDialogRect(w, &unit);
    HDC dc = GetDC(w);
    int y = unit.top;
    for (int i : {0, 1}) {
        const wchar_t *t = i ? q.text : q.heading;
        RECT r = {0, 0, unit.right, 0};
        const HGDIOBJ old = SelectObject(dc, i ? font : q.font);
        DrawTextW(dc, t, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
        HWND c = CreateWindowExW(0, L"STATIC", t, WS_CHILD | WS_VISIBLE | SS_NOPREFIX, unit.left, y, unit.right, r.bottom, w, nullptr, nullptr, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)(i ? font : q.font), FALSE);
        y += r.bottom + unit.top;
    }
    ReleaseDC(w, dc);
    const int at = MulDiv(y, 8, unit.bottom) + 3;  // in dialog units again
    for (int i : {0, 1}) {
        RECT r = {i ? 217 : 163, at, i ? 267 : 213, at + 14};
        MapDialogRect(w, &r);
        HWND c = CreateWindowExW(0, L"BUTTON", i ? L"Cancel" : q.yes, WS_CHILD | WS_VISIBLE | WS_TABSTOP | (i ? BS_PUSHBUTTON : BS_DEFPUSHBUTTON), r.left, r.top, r.right - r.left, r.bottom - r.top, w, (HMENU)(INT_PTR)(i ? IDCANCEL : IDOK), nullptr, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, FALSE);
        control(c);
    }
    fit(w, 274, at + 21);
    MessageBeep(MB_ICONQUESTION);
    SetFocus(GetDlgItem(w, IDOK));
    return FALSE;
}

bool ask(HWND parent, const wchar_t *title, const wchar_t *heading, const wchar_t *text, const wchar_t *yes) {
    Question q = {heading, text, yes, nullptr};
    const bool r = dialog(parent, title, askProc, (LPARAM)&q) == IDOK;
    DeleteObject(q.font);
    return r;
}

int barHeight(HWND w) { return on() && GetWindowLongW(w, GWL_STYLE) & WS_CAPTION ? px(w, kBar) : 0; }

void barButton(HWND b, wchar_t glyph) {
    SetPropW(b, kGlyph, (HANDLE)(UINT_PTR)glyph);
    wchar_t name[64] = L"";
    GetWindowTextW(b, name, 64);
    tip(b, name);
}

// As MonitorMage's: its surface, thin border, round corners and small Bahnschrift.
static HRGN tipShape(HWND w, int inset) {
    RECT r;
    GetWindowRect(w, &r);
    const int d = (std::max)(px(w, 8) - 2 * inset, 1);
    return CreateRoundRectRgn(inset, inset, r.right - r.left - inset, r.bottom - r.top - inset, d, d);
}

static LRESULT CALLBACK tipProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR font) {
    if (msg == WM_NCDESTROY) DeleteObject((HFONT)font), RemoveWindowSubclass(w, tipProc, 1);
    const LRESULT r = msg == WM_NCPAINT ? 0 : DefSubclassProc(w, msg, wp, lp);
    if (msg == WM_WINDOWPOSCHANGED && !(((WINDOWPOS *)lp)->flags & SWP_NOSIZE)) SetWindowRgn(w, tipShape(w, 0), TRUE);
    if (msg == WM_NCPAINT || msg == WM_PAINT) {
        RECT b;
        GetWindowRect(w, &b), OffsetRect(&b, -b.left, -b.top);
        HDC dc = GetWindowDC(w);
        HRGN edge = tipShape(w, 0), inside = tipShape(w, 1), middle = CreateRectRgn(2, 2, b.right - 2, b.bottom - 2);
        HBRUSH border = CreateSolidBrush(kBorder), fill = CreateSolidBrush(kSurface);
        CombineRgn(edge, edge, inside, RGN_DIFF), CombineRgn(inside, inside, middle, RGN_DIFF);  // over the edge Windows drew
        FillRgn(dc, inside, fill), FillRgn(dc, edge, border);
        for (HGDIOBJ o : {(HGDIOBJ)edge, (HGDIOBJ)inside, (HGDIOBJ)middle, (HGDIOBJ)border, (HGDIOBJ)fill}) DeleteObject(o);
        ReleaseDC(w, dc);
    }
    return r;
}

void tipLook(HWND w) {
    if (!on() || !w) return;
    SetWindowTheme(w, L"", L"");
    HFONT font = CreateFontW(-px(w, 11), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Bahnschrift");
    SendMessageW(w, WM_SETFONT, (WPARAM)font, FALSE);
    RECT margin = {px(w, 6), px(w, 3), px(w, 6), px(w, 3)};
    SendMessageW(w, TTM_SETMARGIN, 0, (LPARAM)&margin);
    SendMessageW(w, TTM_SETTIPBKCOLOR, kSurface, 0), SendMessageW(w, TTM_SETTIPTEXTCOLOR, kText, 0);
    SetWindowSubclass(w, tipProc, 1, (DWORD_PTR)font);
}

HWND tips(HWND owner) {
    HWND w = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, owner, nullptr, nullptr, nullptr);
    SendMessageW(w, TTM_SETMAXTIPWIDTH, 0, px(owner, 320));  // so that long texts wrap
    SendMessageW(w, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    tipLook(w);
    return w;
}

void tip(HWND w, HWND c, const wchar_t *text, const RECT *part) {
    TOOLINFOW t = {TTTOOLINFOW_V1_SIZE, (part ? 0u : TTF_IDISHWND) | TTF_SUBCLASS, part ? c : GetParent(c), part ? (UINT_PTR)SendMessageW(w, TTM_GETTOOLCOUNT, 0, 0) : (UINT_PTR)c};
    if (part) t.rect = *part;
    t.lpszText = (LPWSTR)text;
    SendMessageW(w, TTM_ADDTOOLW, 0, (LPARAM)&t);
}

void tip(HWND c, const wchar_t *text) { tip(tips(GetParent(c)), c, text); }

void bar(HWND w) {
    if (!on()) return;
    const struct { const wchar_t *name; int id; wchar_t glyph; } own[] = {{L"Minimise", ID_MINIMISE, '-'}, {L"Maximise", ID_MAXIMISE, '+'}, {L"Close", ID_CLOSE, 'x'}};
    for (const auto &o : own) {  // no tab stops: Alt+Space and Alt+F4 are the keyboard's way
        HWND b = CreateWindowExW(0, L"BUTTON", o.name, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 1, 1, w, (HMENU)(INT_PTR)o.id, nullptr, nullptr);
        control(b), barButton(b, o.glyph);
    }
    SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);  // asks WM_NCCALCSIZE again
}

void idle(HWND c, bool yes) {
    if (yes == (GetPropW(c, kIdle) != nullptr)) return;
    if (yes) SetPropW(c, kIdle, (HANDLE)1);
    else RemovePropW(c, kIdle);
    InvalidateRect(c, nullptr, FALSE);
}

void warn(HWND tabs, int i, bool yes) {
    const std::wstring room = on() ? L"     " : L"! ";  // Windows draws the tabs itself in high contrast
    wchar_t text[64] = L"";
    TCITEMW it = {TCIF_TEXT | TCIF_PARAM};
    it.pszText = text, it.cchTextMax = 64;
    SendMessageW(tabs, TCM_GETITEMW, i, (LPARAM)&it);
    if (yes == (it.lParam != 0)) return;
    std::wstring name = text;
    name = yes ? room + name : name.substr((std::min)(room.size(), name.size()));
    it.pszText = &name[0], it.lParam = yes;
    SendMessageW(tabs, TCM_SETITEMW, i, (LPARAM)&it);
    InvalidateRect(tabs, nullptr, FALSE);
}

void barTabs(HWND tabs, int width) {
    SetPropW(tabs, kBarTabs, (HANDLE)1);
    if (const int h = barHeight(GetParent(tabs))) TabCtrl_SetItemSize(tabs, width, h - px(tabs, 8));  // as tall as the buttons beside them
}

static HFONT barFont(HWND w) { return CreateFontW(-px(w, 12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Bahnschrift"); }  // as the settings, 9 points

int barButtonWidth(HWND w) { return px(w, 44); }

void placeButton(HWND b, int x) {
    HWND w = GetParent(b);
    SetWindowPos(b, nullptr, x, px(w, 4), px(w, 39), barHeight(w) - px(w, 8), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
}

RECT placeBar(HWND w) {
    const int h = barHeight(w);
    RECT r = {};
    if (!h) return r;
    GetClientRect(w, &r);
    int right = r.right - px(w, 44);
    for (int id : {ID_CLOSE, ID_MAXIMISE, ID_MINIMISE}) placeButton(GetDlgItem(w, id), right), right -= barButtonWidth(w);
    r.bottom = h, InvalidateRect(w, &r, TRUE);
    wchar_t title[100] = L"";
    GetWindowTextW(w, title, 100);
    HDC dc = GetDC(w);
    HFONT font = barFont(w);
    const HGDIOBJ old = SelectObject(dc, font);
    SIZE s = {};
    GetTextExtentPoint32W(dc, title, (int)wcslen(title), &s);
    SelectObject(dc, old), DeleteObject(font), ReleaseDC(w, dc);
    return {px(w, 38) + s.cx + px(w, 16), 0, right + px(w, 34), h};
}

bool barMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp, LRESULT &result) {
    const int h = barHeight(w);
    if (!h) return false;
    const int border = GetSystemMetricsForDpi(SM_CYSIZEFRAME, GetDpiForWindow(w)) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, GetDpiForWindow(w));
    switch (msg) {
    case WM_NCCALCSIZE: {  // the sides and the bottom keep Windows' frame, for its shadow and resizing; the top is ours
        RECT &r = *(RECT *)lp;  // the same place whether wp says NCCALCSIZE_PARAMS or RECT
        const LONG top = r.top;
        result = DefWindowProcW(w, msg, wp, lp);
        r.top = top + (IsZoomed(w) ? border : 0);  // a maximised window sticks out by its border
        return true;
    }
    case WM_NCHITTEST: {
        result = DefWindowProcW(w, msg, wp, lp);
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(w, &p);
        if (result == HTCLIENT && p.y < h) result = p.y < border && !IsZoomed(w) ? HTTOP : p.x < px(w, 34) ? HTSYSMENU : HTCAPTION;
        return true;
    }
    case WM_ACTIVATE: {
        RECT r;
        GetClientRect(w, &r), r.bottom = h;
        InvalidateRect(w, &r, TRUE);
        break;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        const int saved = SaveDC(dc);
        DrawIconEx(dc, px(w, 13), px(w, 10), (HICON)GetClassLongPtrW(w, GCLP_HICONSM), px(w, 16), px(w, 16), 0, nullptr, DI_NORMAL);
        wchar_t text[100] = L"";
        GetWindowTextW(w, text, 100);
        HFONT font = barFont(w);
        SelectObject(dc, font), SetBkMode(dc, TRANSPARENT), SetTextColor(dc, GetActiveWindow() == w ? kText : kMuted);
        RECT r;
        GetClientRect(w, &r);
        r.left = px(w, 38), r.bottom = h;
        DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        RestoreDC(dc, saved), DeleteObject(font);
        EndPaint(w, &ps);
        result = 0;
        return true;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id < ID_MINIMISE || id > ID_CLOSE) break;
        PostMessageW(w, WM_SYSCOMMAND, id == ID_CLOSE ? SC_CLOSE : id == ID_MINIMISE ? SC_MINIMIZE : IsZoomed(w) ? SC_RESTORE : SC_MAXIMIZE, 0);
        result = 0;
        return true;
    }
    }
    return false;
}

void colours(HWND w, COLORREF from, COLORREF middle, COLORREF to) {
    const COLORREF c[] = {from, middle, to};
    for (int i = 0; i < 3; i++) SetPropW(w, kColour[i], (HANDLE)((UINT_PTR)c[i] + 1));
}

} // namespace theme
} // namespace ps3eye
