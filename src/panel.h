// The camera settings controls, made in code from one table, inside a dialog given to
// Panel::handle: the filter's property page, the rundll32 window and the settings app use it.
// Tabs, in the order of what happens to a picture: Camera, White balance, Processing and Picture; then Sound; a host can add its own (the settings app adds About).
// Changes are saved at once; a streaming camera in any app picks them up from the registry,
// and the panel follows changes made elsewhere.
#pragma once
#include <windows.h>
#include "settings.h"
#include "ps3eye.h"
#include <vector>

namespace ps3eye {

// How often each brightness occurs in a picture, per channel, and its darkest and brightest value.
struct Scope {
    uint32_t n[3][256] = {};  // red, green, blue
    int lo = 0, hi = 0;
};
// Draws it, the channels' colours added up, and with `curve` the picture adjustments over it as MonitorMage does:
// input across, output up, the dotted diagonal for no change.
void drawScope(HDC dc, const RECT &r, const Scope &s, const Settings *curve);

class Panel {
public:
    // Dialog size the controls need, in dialog units.
    static constexpr int kColumn = 244, kWidth = 2 * kColumn, kHeight = 210;  // two columns, under the tabs
    static constexpr int kTop = 22;  // where a tab's content starts
    static constexpr int kStackedHeight = 342;  // with the second column under the first, for a window beside the picture
    static constexpr int kCameraTab = 0, kWhiteTab = 1, kProcessingTab = 2, kPictureTab = 3, kSoundTab = 4;
    static constexpr int kWbBottom = 101;  // under the sliders (White balance tab, left column)
    static constexpr int kSoundBottom = 97;  // under the microphone controls (Sound tab, left column)
    static constexpr int kDarkBottom = 37;  // under the dark frame checkbox (Processing tab, left column)
    explicit Panel(bool stacked = false) : stacked_(stacked) {}
    // Where a tab's second column starts, in dialog units.
    POINT second(int tab) const {
        static constexpr int under[] = {187, 120, 96, 169, 123};  // the first columns' lower ends (paneltest checks the rows against them)
        return stacked_ ? POINT{0, under[tab]} : POINT{kColumn, kTop};
    }
    // Returns true when the user changed the settings. `window`: adds a Close button.
    bool handle(HWND dlg, UINT msg, WPARAM wp, LPARAM lp, bool window);
    // Whose settings it shows and changes (cameraOn). Before the controls are made: without a dialog.
    void setCamera(HWND dlg, const std::wstring &camera);
    Settings settings() const { return loadSettings(camera_); }
    void revert(const Settings &s) { saveSettings(s, camera_); }
    // What the camera uses now (settings app only). Sliders that automatic mode controls show it, and switching
    // automatic off keeps it as the manual value.
    // mostLines: the longest exposure in this mode; squeezedOnly: it arrives compressed or not at all.
    void live(HWND dlg, const Camera::Live &l, int mostLines, bool squeezedOnly = false);
    void levels(HWND dlg, int black, int white);  // likewise what Settings::autoLevels found
    void strength(HWND dlg, int v);  // and how strong the automatic noise filter is; 0: not known
    void scope(HWND dlg, const Scope &s);  // the picture now, behind the curve on the Picture tab (settings app only)
    // A host's own tab, and controls on it (dialog units, y from kTop). Messages from them reach the host's dialog proc.
    int addTab(const wchar_t *name);
    HWND add(HWND dlg, int tab, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id);
    int tab() const { return tab_; }
    void warn(int tab, bool on);  // a warning sign on its tab
    // Greys out the camera's settings (not the microphone's) while its dark frames are captured.
    void lock(HWND dlg, bool on) { if (on != locked_) locked_ = on, update(dlg); }

private:
    void create(HWND dlg, bool window);
    void show(HWND dlg);
    bool changed(HWND dlg);
    void update(HWND dlg);
    void calibrate(HWND dlg);
    void result(HWND dlg, int r);
    Settings s_;
    std::wstring camera_;
    SettingsWatch watch_;
    ULONGLONG pending_ = 0;
    Camera::Live live_ = {};
    Scope scope_;
    bool haveLive_ = false;
    int mostLines_ = 508;
    ULONGLONG turned_ = 0;  // when two exposures last took turns, or a mode or camera was new
    bool idle_ = false;     // they are on, but haven't for a while
    bool squeezedOnly_ = false;  // Settings::compress shows on and can't be changed; what is set is kept for the other modes
    int black_ = 0, white_ = 0;  // 0 and 0: not known
    int strength_ = 0;
    bool liveValue(int Settings::*p, int &v) const;
    void select(int tab);
    std::vector<std::pair<HWND, int>> ctl_;  // every control and its tab (-1: all of the panel's own tabs)
    HWND tabs_ = nullptr, tips_[5] = {};  // tips_: each own tab's hover texts
    int tab_ = 0;
    bool locked_ = false, stacked_;
};

} // namespace ps3eye
