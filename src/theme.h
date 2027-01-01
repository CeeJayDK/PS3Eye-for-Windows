// The dark look of the settings windows, after MonitorMage: its colours, and drawing of buttons, check boxes, sliders, menus and
// tabs. With Windows' high contrast on, everything keeps Windows' own look.
#pragma once
#include <windows.h>

namespace ps3eye {
namespace theme {

constexpr COLORREF kBack = RGB(37, 39, 43), kSurface = RGB(46, 49, 54), kText = RGB(231, 233, 237), kMuted = RGB(158, 164, 174),
                   kBorder = RGB(85, 91, 101), kAccent = RGB(85, 182, 233), kPressed = RGB(66, 71, 79), kClose = RGB(196, 72, 72);
bool on();                  // false in high contrast
void window(HWND parent);   // the background and texts of a window that holds controls, or a dialog
// A dialog of our own with nothing in it; proc adds the controls on WM_INITDIALOG and then calls fit with the size in dialog units.
INT_PTR dialog(HWND parent, const wchar_t *title, DLGPROC proc, LPARAM lp);
void fit(HWND dlg, int w, int h);  // also puts it in the middle of its parent's window
bool ask(HWND parent, const wchar_t *title, const wchar_t *heading, const wchar_t *text, const wchar_t *yes = L"OK");  // instead of Windows' message box; false: Cancel
void control(HWND c);       // draws this button, check box, slider, drop-down menu or tab row
void frame(HWND top);       // Windows' title bar, dark: for dialogs
// A title bar of our own, as MonitorMage has: 36 high, part of the window's client area, so there is room for buttons in it.
// Nothing changes with high contrast on, or without a border (full screen): barHeight() is 0 then.
int barHeight(HWND top);
void bar(HWND top);  // adds it, with its minimise, maximise and close buttons
void barButton(HWND button, wchar_t glyph);  // this push button is an icon in the bar
RECT placeBar(HWND top);  // on WM_SIZE. Returns the free part, between the title and the window's own buttons
int barButtonWidth(HWND top);            // with the space after it
void placeButton(HWND button, int x);    // a barButton of the program's own
void tip(HWND control, const wchar_t *text);  // a text that shows while the mouse rests on it
void tipLook(HWND tooltip);  // for one that a control made by itself
HWND tips(HWND owner);  // for many of them, which can be turned off together (TTM_ACTIVATE)
void tip(HWND tips, HWND control, const wchar_t *text, const RECT *part = nullptr);  // part: only there, in the control's coordinates
void idle(HWND checkBox, bool on);    // looks greyed out, but can still be clicked: it is on and does nothing now
void warn(HWND tabs, int i, bool on);  // a warning sign before this tab's name
void barTabs(HWND tabs, int width);  // this tab control stands in the bar, as a browser's tabs do
bool barMessage(HWND top, UINT msg, WPARAM wp, LPARAM lp, LRESULT &result);  // true: done with it
// A slider that sets a colour: its track runs from one through the middle to the other, and the thumb has the colour where it is.
void colours(HWND slider, COLORREF from, COLORREF middle, COLORREF to);
HBRUSH backBrush();

} // namespace theme
} // namespace ps3eye
