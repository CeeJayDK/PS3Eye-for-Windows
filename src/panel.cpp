#define ISOLATION_AWARE_ENABLED 1  // themed common controls inside host apps too
#include "panel.h"
#include <commctrl.h>
#include <math.h>
#include <stdio.h>
#include <algorithm>
#include <vector>
#include "ps3eye.h"
#include "image.h"
#include "tasks.h"
#include "theme.h"

namespace ps3eye {
namespace {

enum Kind { kCheck, kSlider, kCombo };
const wchar_t *const kWbItems[] = {L"Manual (Red, Green, Blue)", L"Automatic", L"Light colour (Kelvin)"};
const wchar_t *const kFlickerItems[] = {L"Off", L"Automatic (by Windows region)", L"50 Hz mains", L"60 Hz mains"};
const wchar_t *const kNoiseItems[] = {L"Off", L"Each microphone, then combined (smoother)", L"After combining (clearer voice)",
                                      L"Neural network (best for speech)"};
const wchar_t *const kSharpenItems[] = {L"Off", L"Normal", L"Wider (less grain, softer detail)", L"Pyramid (a little stronger)"};
struct Row {
    int tab;  // kTabCamera to kTabSound
    int Settings::*p;
    const wchar_t *label;
    Kind kind;
    const wchar_t *const *items;  // kCombo: one per value from 0
    bool gapBefore;
    bool newColumn;  // starts the tab's second column
    bool beside;     // in the row above, at its right half
};
enum { kTabCamera, kTabWhite, kTabProcessing, kTabPicture, kTabSound, kOwnTabs, kAllOwnTabs = -1 };
const wchar_t *const kTabNames[] = {L"Camera", L"White balance", L"Processing", L"Picture", L"Sound"};
const Row kRows[] = {
    {kTabCamera, &Settings::lowLatency, L"Low latency (tracking, lag measurement)", kCheck, nullptr, false},
    {kTabCamera, &Settings::autoExposure, L"Automatic exposure and gain", kCheck, nullptr, true},
    {kTabCamera, &Settings::exposure, L"Exposure", kSlider, nullptr, false},
    {kTabCamera, &Settings::gain, L"Gain", kSlider, nullptr, false},
    {kTabCamera, &Settings::lift, L"Digital gain", kSlider, nullptr, false},
    {kTabCamera, &Settings::keepBright, L"Keep detail in the brightest parts", kCheck, nullptr, false},
    {kTabCamera, &Settings::hdr, L"Two exposures in turn (HDR)", kCheck, nullptr, false},
    {kTabCamera, &Settings::quick, L"Shorter exposure when something moves fast", kCheck, nullptr, false},
    {kTabCamera, &Settings::antiFlicker, L"Light flicker", kCombo, kFlickerItems, false},
    {kTabCamera, &Settings::flickerSoft, L"In dim light: longer exposure, flicker bands removed", kCheck, nullptr, false},
    {kTabCamera, &Settings::flickerTube, L"Fast frame rates: flicker of tube lights removed", kCheck, nullptr, false},
    {kTabCamera, &Settings::compress, L"Less USB data: the camera compresses the picture", kCheck, nullptr, false},
    {kTabWhite, &Settings::whiteBalance, L"White balance", kCombo, kWbItems, false},
    {kTabWhite, &Settings::kelvin, L"Light colour", kSlider, nullptr, false},
    {kTabWhite, &Settings::red, L"Red", kSlider, nullptr, false},
    {kTabWhite, &Settings::green, L"Green", kSlider, nullptr, false},
    {kTabWhite, &Settings::blue, L"Blue", kSlider, nullptr, false},
    {kTabWhite, &Settings::wbSpeed, L"Speed", kSlider, nullptr, false},
    // In the order it is done. Flicker bands and two exposures (Camera tab) come after the dark frames.
    {kTabProcessing, &Settings::darkFrame, L"Dark frame subtraction (fixed pattern noise)", kCheck, nullptr, false},
    {kTabProcessing, &Settings::denoise, L"Noise filter (off with Low latency)", kCheck, nullptr, false, true},
    {kTabProcessing, &Settings::denoiseAuto, L"Automatic: stronger the less light there is", kCheck, nullptr, false},
    {kTabProcessing, &Settings::denoiseStrength, L"Strength", kSlider, nullptr, false},
    {kTabProcessing, &Settings::shading, L"Lens shading correction (brighter corners)", kCheck, nullptr, true},
    {kTabProcessing, &Settings::shadingStrength, L"Strength", kSlider, nullptr, false},
    {kTabProcessing, &Settings::demosaic, L"Sharper detail, fewer false colours", kCheck, nullptr, true},
    {kTabPicture, &Settings::brightness, L"Brightness", kSlider, nullptr, false},
    {kTabPicture, &Settings::contrast, L"Contrast", kSlider, nullptr, false},
    {kTabPicture, &Settings::pivot, L"Pivot", kSlider, nullptr, false},
    {kTabPicture, &Settings::shadows, L"Shadows", kSlider, nullptr, false},
    {kTabPicture, &Settings::gamma, L"Gamma (mid)", kSlider, nullptr, false},
    {kTabPicture, &Settings::highlights, L"Highlights", kSlider, nullptr, false},
    {kTabPicture, &Settings::warmth, L"Warmth", kSlider, nullptr, false},
    {kTabPicture, &Settings::tint, L"Magenta\u2013green", kSlider, nullptr, false},
    {kTabPicture, &Settings::saturation, L"Saturation", kSlider, nullptr, false},
    {kTabPicture, &Settings::vibrance, L"Vibrance", kSlider, nullptr, false},
    {kTabPicture, &Settings::hue, L"Hue", kSlider, nullptr, false},
    {kTabPicture, &Settings::adjust, L"Adjustments on", kCheck, nullptr, false, true},
    {kTabPicture, &Settings::mirror, L"Mirror", kCheck, nullptr, false, false, true},
    {kTabPicture, &Settings::flip, L"Upside down", kCheck, nullptr, false, false, true},
    {kTabPicture, &Settings::tone, L"Camera look", kSlider, nullptr, true},
    {kTabPicture, &Settings::autoLevels, L"Automatic levels: use the whole range", kCheck, nullptr, false},
    {kTabPicture, &Settings::blackPoint, L"Black point", kSlider, nullptr, false},
    {kTabPicture, &Settings::whitePoint, L"White point", kSlider, nullptr, false},
    {kTabPicture, &Settings::sharpen, L"LumaSharpen", kCombo, kSharpenItems, true},
    {kTabPicture, &Settings::sharpness, L"Strength", kSlider, nullptr, false},
    {kTabPicture, &Settings::sharpLimit, L"Limit", kSlider, nullptr, false},
    {kTabSound, &Settings::micClean, L"Clean up the sound, combining the four microphones", kCheck, nullptr, false},
    {kTabSound, &Settings::micNoise, L"Less noise", kCombo, kNoiseItems, false},
    {kTabSound, &Settings::micStrength, L"Strength", kSlider, nullptr, false},
    {kTabSound, &Settings::micVoice, L"Voice filter: removes rumble (off for music)", kCheck, nullptr, true},
    {kTabSound, &Settings::micCutoff, L"Cuts below", kSlider, nullptr, false},
};
const int kNumRows = sizeof kRows / sizeof kRows[0];
// What each setting does, shown while the mouse rests on it. Short: the guide has the rest. The delays were measured.
const struct { int Settings::*p; const wchar_t *text; } kTips[] = {
    {&Settings::lowLatency, L"The newest picture possible, for eye and motion tracking: exposures of at most 2 ms, no noise filter. Darker and grainier in dim light. Leave it off for video calls."},
    {&Settings::compress, L"For many cameras at once, or a USB port, hub or extension that can't carry so much. The camera sends its picture as JPEG, about a sixth of the data, up to a third in dim light, at every resolution and frame rate. If pictures still get lost, it compresses more. Fine detail gets a little coarser. The picture stops for a moment when you change this.\n\nRecommended: off, unless pictures get lost or the picture stutters."},
    {&Settings::autoExposure, L"Keeps the picture bright enough. In dim light it chooses long exposures; half of the exposure counts as delay.\n\nRecommended: on. Turn it off to set the three sliders yourself; they start from what it had found."},
    {&Settings::exposure, L"How long the sensor collects light. Longer: brighter with less grain, but moving things blur. Half of it counts as delay: 16 ms make the picture 8 ms older."},
    {&Settings::gain, L"How much the sensor amplifies its signal. More: brighter, but bright parts blow out sooner. No delay."},
    {&Settings::lift, L"Brightens the picture afterwards, on the PC, and is kinder to bright parts than Gain. No delay."},
    {&Settings::keepBright, L"Lamps and windows keep their detail up to twice as far before they turn plain white, for a little less contrast in bright parts.\n\nRecommended: on."},
    {&Settings::hdr, L"For a window or a lamp in the picture. Every second picture is taken darker, and what is plain white in the bright one comes from the darker one. With automatic exposure it only happens while something is too bright and it helps; meanwhile this is grey. Never over 250 fps. Things that move fast can look a little grainier. No measurable delay.\n\nRecommended: on."},
    {&Settings::quick, L"With automatic exposure in good light: while something moves fast, the exposure is a half or a quarter as long and Gain makes up for it. Less smear, but a little more grain until a second and a half after it has stopped. It takes about a fifth of a second to notice. No effect in dim light, or while two exposures take turns."},
    {&Settings::antiFlicker, L"Lamps flicker with the mains, which makes dark bands roll through the picture. This keeps the exposure in step with them: 50 times a second in Europe and most of the world, 60 in the Americas.\n\nRecommended: Automatic."},
    {&Settings::flickerSoft, L"In dim light, keeping in step with the lamps would cost light. With this on the exposure may be longer, so there is less grain, and the bands that then appear are taken out afterwards.\n\nRecommended: on. Turn it off if you see bands in the dark."},
    {&Settings::flickerTube, L"For fluorescent tubes above 50 fps, where no exposure is long enough to even out all of their flicker. It learns the rest in each part of the picture, within about a second, and takes it out. Without such light it does nothing.\n\nRecommended: on."},
    {&Settings::whiteBalance, L"Makes white things white in the light of your room.\n\nRecommended: Automatic. If its colours keep changing, choose Light colour and set what your bulbs are."},
    {&Settings::kelvin, L"The colour of the light in the room, as printed on bulbs: 2700 K is warm white, 4000 K neutral, 6500 K daylight. For Light colour (Kelvin)."},
    {&Settings::red, L"How much red is amplified. For Manual; Pick a white spot sets all three for you."},
    {&Settings::green, L"How much green is amplified. For Manual; Pick a white spot sets all three for you."},
    {&Settings::blue, L"How much blue is amplified. For Manual; Pick a white spot sets all three for you."},
    {&Settings::wbSpeed, L"How fast Automatic follows when the light changes. Slower is steadier."},
    {&Settings::darkFrame, L"Every sensor has faint stripes and specks of its own, which show in dim light. This takes them away. It needs dark frames, taken once for each camera with the lens covered: Capture dark frames. Until then it makes do with bias frames, which the app takes by itself.\n\nRecommended: on."},
    {&Settings::denoise, L"Removes grain by averaging each point over the last pictures, where nothing moves. Moving things are left out of that, so they stay sharp and leave no trail. About 0.2 ms of delay: it only looks back.\n\nRecommended: on, with Automatic."},
    {&Settings::denoiseAuto, L"Averages as many pictures as the light calls for: a few in good light, up to 100 in the dark. The slider then shows how strong it is now.\n\nRecommended: on."},
    {&Settings::denoiseStrength, L"How many pictures are averaged, the same everywhere: 2 to 100. More: less grain, but faint changes come through later. Turn Automatic off to set it."},
    {&Settings::shading, L"The lens makes the corners a little darker; this brightens them. Calibrate... measures your own lens on an evenly lit white wall. The difference is small. No measurable delay."},
    {&Settings::shadingStrength, L"How much the corners are brightened. 100 % evens the calibration out completely, but also makes the grain there stronger."},
    {&Settings::demosaic, L"The sensor sees only one colour per point; the others are worked out from its neighbours. This follows edges while doing so. Less than 0.1 ms of delay.\n\nRecommended: on."},
    {&Settings::brightness, L"Moves everything up or down by the same amount. If the picture is too dark, try Gamma first: it keeps black black."},
    {&Settings::contrast, L"More: bright parts brighter and dark parts darker. Black stays black and white stays white. It moves Shadows and Highlights."},
    {&Settings::pivot, L"The tone that Contrast leaves alone. Higher: a brighter picture."},
    {&Settings::shadows, L"Brightens or darkens only the dark parts."},
    {&Settings::gamma, L"Brightens or darkens the middle tones, such as faces. Black and white stay."},
    {&Settings::highlights, L"Brightens or darkens only the bright parts."},
    {&Settings::warmth, L"Tints the picture: right is warmer (yellow), left is colder (blue). For wrong colours use White balance instead."},
    {&Settings::tint, L"Tints the picture: right is greener, left is more magenta. For wrong colours use White balance instead."},
    {&Settings::saturation, L"How strong the colours are. 0 is black and white."},
    {&Settings::vibrance, L"Like Saturation, but mostly for pale colours: strong ones hardly change, so they don't blow out."},
    {&Settings::hue, L"Turns all colours around the colour wheel. For fun, or for a strange lamp."},
    {&Settings::adjust, L"Everything on this tab except Mirror and Upside down. Turn it off for a moment to compare; the values are kept. No measurable delay."},
    {&Settings::mirror, L"Left becomes right, as in a mirror. Many video call apps already mirror the picture you see of yourself, but not what others see."},
    {&Settings::flip, L"For a camera that hangs from the ceiling: turn Mirror on too."},
    {&Settings::tone, L"How tones are drawn. 0 is the sensor's own flat look with a grey black; 100 is like a Canon or Nikon, with deeper black and bright parts that fade gently to white."},
    {&Settings::autoLevels, L"Makes the darkest part of the picture black and the brightest white. It follows within a second or so. Contrast is raised 2.5 times at most, and grain with it. A picture that already goes from black to white stays as it is. No delay.\n\nRecommended: on."},
    {&Settings::blackPoint, L"The level in the camera's picture that becomes black (0): so 26 means that the darkest part was 26 and is now 0. With Automatic levels it shows what was found."},
    {&Settings::whitePoint, L"The level in the camera's picture that becomes white (255). With Automatic levels it shows what was found."},
    {&Settings::sharpen, L"Makes edges and fine detail crisper, by brightness only, so colours stay as they are. Wider sharpens coarser detail and brings out less grain; Normal is the finest. It sharpens grain too: use it with the noise filter. Less than 0.1 ms of delay."},
    {&Settings::sharpness, L"How much LumaSharpen adds. The settings app can show what it adds."},
    {&Settings::sharpLimit, L"The most LumaSharpen may change a pixel. Lower: no bright or dark lines along edges."},
    {&Settings::micClean, L"Combines the camera's four microphones into one clear sound, for every app. Off: apps get the four as they are. No delay by itself; Less noise has some.\n\nRecommended: on."},
    {&Settings::micNoise, L"Neural network is the clearest for voices, but lowers music a little. The other two keep music and held notes. Delay: 22 ms for the neural network, 10 ms for the other two, none when off."},
    {&Settings::micStrength, L"How much of the noise goes. 25 suits most rooms. Higher: quieter pauses, but soft sounds and ends of words get thin."},
    {&Settings::micVoice, L"Removes rumble below the voice, such as traffic and knocks on the table. It does not wait: only very deep sound comes later, 1 ms at 200 Hz, 6 ms at 100 Hz.\n\nRecommended: on for talking, off for music."},
    {&Settings::micCutoff, L"Sound deeper than this is removed. 100 Hz suits most voices; higher makes deep voices thin."},
};
enum { ID_CTRL = 1000, ID_VALUE = 1100, ID_DEFAULTS = 1200, ID_CALIBRATE, ID_STATUS, ID_TABS, ID_RESET, ID_CURVE, ID_LESS = 1300, ID_MORE = 1400, TIMER_WATCH = 1 };
int Settings::*const kAdjustments[] = {&Settings::adjust, &Settings::brightness, &Settings::contrast, &Settings::pivot, &Settings::shadows, &Settings::gamma,
                                       &Settings::highlights, &Settings::warmth, &Settings::tint, &Settings::saturation, &Settings::vibrance, &Settings::hue,
                                       &Settings::tone, &Settings::autoLevels, &Settings::blackPoint, &Settings::whitePoint, &Settings::sharpen, &Settings::sharpness, &Settings::sharpLimit};
const struct { int Settings::*p; COLORREF from, middle, to; } kColours[] = {
    {&Settings::kelvin, RGB(255, 147, 41), RGB(255, 236, 224), RGB(160, 195, 255)},
    {&Settings::red, RGB(60, 45, 48), RGB(150, 60, 62), RGB(240, 80, 76)},
    {&Settings::green, RGB(44, 56, 48), RGB(60, 125, 72), RGB(80, 205, 100)},
    {&Settings::blue, RGB(44, 50, 64), RGB(58, 88, 155), RGB(80, 135, 250)},
    {&Settings::warmth, RGB(90, 150, 240), RGB(150, 152, 158), RGB(245, 160, 70)},
    {&Settings::tint, RGB(220, 95, 205), RGB(150, 152, 158), RGB(90, 200, 105)},
};
bool isAdjustment(int Settings::*p) { return std::find(std::begin(kAdjustments), std::end(kAdjustments), p) != std::end(kAdjustments); }

const Field &fieldOf(int Settings::*p) {
    for (int i = 0; i < kNumFields; i++)
        if (kFields[i].p == p) return kFields[i];
    return kFields[0];
}

// Slider step in setting units: light bulbs are sold in 100 K steps, so Kelvin moves by 100.
int unit(int Settings::*p) { return p == &Settings::kelvin ? 100 : p == &Settings::micCutoff ? 10 : 1; }

// A double click or a right click on a slider: back to its default, as if it was moved there. Windows' sliders don't get double clicks as such.
LRESULT CALLBACK sliderProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR standard) {
    thread_local HWND clicked;
    thread_local LONG when;
    thread_local POINT where;
    bool reset = msg == WM_RBUTTONUP;
    if (msg == WM_LBUTTONDOWN) {
        const POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
        const LONG now = GetMessageTime();
        reset = clicked == w && (UINT)(now - when) <= GetDoubleClickTime() && abs(p.x - where.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 && abs(p.y - where.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        clicked = reset ? nullptr : w, when = now, where = p;
    }
    if (reset) {
        SendMessageW(w, TBM_SETPOS, TRUE, (LPARAM)standard);
        SendMessageW(GetParent(w), WM_HSCROLL, TB_ENDTRACK, (LPARAM)w);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, sliderProc, 2);
    return DefSubclassProc(w, msg, wp, lp);
}

bool enabled(const Settings &s, int Settings::*p) {
    if (p == &Settings::exposure || p == &Settings::gain || p == &Settings::lift) return !s.autoExposure;
    if (p == &Settings::kelvin) return s.whiteBalance == kWbKelvin;
    if (p == &Settings::blackPoint || p == &Settings::whitePoint) return s.adjust && !s.autoLevels;
    if (p == &Settings::sharpness || p == &Settings::sharpLimit) return s.adjust && s.sharpen;
    if (isAdjustment(p)) return s.adjust || p == &Settings::adjust;
    if (p == &Settings::wbSpeed) return s.whiteBalance == kWbAuto;
    if (p == &Settings::red || p == &Settings::green || p == &Settings::blue) return s.whiteBalance == kWbManual;
    if (p == &Settings::antiFlicker || p == &Settings::denoise || p == &Settings::hdr) return !s.lowLatency;
    if (p == &Settings::quick) return s.autoExposure && !s.lowLatency;
    if (p == &Settings::flickerSoft) return !s.lowLatency && s.antiFlicker != kFlickerOff;
    if (p == &Settings::flickerTube) return !s.lowLatency && s.antiFlicker != kFlickerOff && s.flickerSoft;
    if (p == &Settings::denoiseAuto) return s.denoise != 0 && !s.lowLatency;
    if (p == &Settings::denoiseStrength) return s.denoise && !s.denoiseAuto && !s.lowLatency;
    if (p == &Settings::shadingStrength) return s.shading != 0;
    if (p == &Settings::micNoise || p == &Settings::micVoice) return s.micClean != 0;
    if (p == &Settings::micStrength) return s.micClean && s.micNoise != kMicNoiseOff;
    if (p == &Settings::micCutoff) return s.micClean && s.micVoice;
    return true;
}

} // namespace

void drawScope(HDC dc, const RECT &r, const Scope &s, const Settings *curve) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w < 8 || h < 8) return;
    std::vector<uint32_t> px((size_t)w * h);
    uint8_t lut[3][256];
    if (curve) Processor::curve(*curve, lut);
    double top = 1;  // square-root height, so small counts show
    for (auto &c : s.n) for (uint32_t n : c) top = (std::max)(top, sqrt((double)n));
    const double half = h / 200.0 + 0.3;  // of the lines' width
    for (int x = 0; x < w; x++) {
        const int a = x * 256 / w, b = (std::max)((x + 1) * 256 / w, a + 1);
        double bar[3] = {}, at[3], steep[3];
        for (int c = 0; c < 3; c++) {
            for (int i = a; i < b; i++) bar[c] = (std::max)(bar[c], sqrt((double)s.n[c][i]) / top * (h - 2));
            if (!curve) continue;
            const double pos = x * 255.0 / (w - 1);
            const int i = (std::min)((int)pos, 254), l = (std::max)(i - 4, 0), u = (std::min)(i + 5, 255);
            at[c] = (h - 1) * (1 - (lut[c][i] + (lut[c][i + 1] - lut[c][i]) * (pos - i)) / 255);
            const double slope = (lut[c][u] - lut[c][l]) / (double)(u - l) * h / w;
            steep[c] = sqrt(1 + slope * slope);
        }
        const bool grid = x == w / 4 || x == w / 2 || x == w * 3 / 4;
        const double diagonal = (h - 1) * (1 - x / (double)(w - 1));
        for (int y = 0; y < h; y++) {
            const bool dot = curve && fabs(y - diagonal) < 0.7 && x % 6 < 3;
            const int back = dot ? 120 : grid || y == h / 4 || y == h / 2 || y == h * 3 / 4 ? 44 : 12;
            uint32_t v = 0;
            for (int c = 0; c < 3; c++) {
                double light = back + (h - y <= bar[c] ? (curve ? 80 : 130) : 0);
                if (curve) light += 255 * (std::min)((std::max)(half + 0.5 - fabs(y - at[c]) / steep[c], 0.0), 1.0);
                v = v << 8 | (uint32_t)(std::min)(light, 255.0);
            }
            px[(size_t)y * w + x] = v;
        }
    }
    BITMAPINFO bi = {{sizeof bi.bmiHeader, w, -h, 1, 32, BI_RGB}};
    SetDIBitsToDevice(dc, r.left, r.top, w, h, 0, 0, 0, h, px.data(), &bi, DIB_RGB_COLORS);
}

bool Panel::handle(HWND dlg, UINT msg, WPARAM wp, LPARAM lp, bool window) {
    switch (msg) {
    case WM_INITDIALOG: create(dlg, window); return false;
    case WM_HSCROLL:
        for (int i = 0; i < kNumRows; i++)
            if ((HWND)lp == GetDlgItem(dlg, ID_CTRL + i)) return changed(dlg);
        return false;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == ID_CALIBRATE) { calibrate(dlg); return false; }
        if (id == ID_RESET) {
            for (auto p : kAdjustments) s_.*p = Settings().*p;
            saveSettings(s_, camera_), show(dlg);
            return true;
        }
        if (id >= ID_LESS && id < ID_MORE + kNumRows && code == BN_CLICKED) {  // one step, as the arrow keys do
            const bool more = id >= ID_MORE;
            HWND c = GetDlgItem(dlg, ID_CTRL + id - (more ? ID_MORE : ID_LESS));
            SendMessageW(c, TBM_SETPOS, TRUE, SendMessageW(c, TBM_GETPOS, 0, 0) + (more ? 1 : -1));
            return changed(dlg);
        }
        if (id == ID_DEFAULTS) {
            if (theme::ask(dlg, L"Defaults", L"Reset all settings?", L"This puts every setting of this camera back to its default, on all tabs: the picture and the sound.", L"&Reset"))
                s_ = Settings(), saveSettings(s_, camera_), show(dlg);
            return true;
        }
        if (id >= ID_CTRL && id < ID_CTRL + kNumRows) {
            Kind k = kRows[id - ID_CTRL].kind;
            if ((k == kCheck && code == BN_CLICKED) || (k == kCombo && code == CBN_SELCHANGE)) return changed(dlg);
        }
        if (window && (id == IDCANCEL || id == IDOK)) EndDialog(dlg, 0);
        return false;
    }
    case WM_DRAWITEM:
        if (wp == ID_CURVE) {
            Settings now = s_;
            liveValue(&Settings::blackPoint, now.blackPoint), liveValue(&Settings::whitePoint, now.whitePoint);
            drawScope(((DRAWITEMSTRUCT *)lp)->hDC, ((DRAWITEMSTRUCT *)lp)->rcItem, scope_, &now);
        }
        return false;
    case WM_NOTIFY:
        if (((NMHDR *)lp)->hwndFrom == tabs_ && ((NMHDR *)lp)->code == TCN_SELCHANGE) select(TabCtrl_GetCurSel(tabs_));
        return false;
    case WM_TIMER:
        if (wp == TIMER_WATCH && WaitForSingleObject(watch_.event(), 0) == WAIT_OBJECT_0) {
            watch_.rearm();
            Settings s = settings();
            if (s != s_) { s_ = s; show(dlg); }  // changed by an app or another window
        }
        if (wp == TIMER_WATCH && pending_) {  // a calibration done by the app that streams
            int c = calibration(camera_);
            if (c != kCalRequested) pending_ = 0, result(dlg, c);
            else if (GetTickCount64() - pending_ > 5000) {
                pending_ = 0;
                setCalibration(kCalIdle, camera_);
                SetDlgItemTextW(dlg, ID_STATUS, L"No frames came: the camera is busy but not streaming");
            }
        }
        return false;
    case WM_DESTROY:
        KillTimer(dlg, TIMER_WATCH);
        for (HWND t : tips_) DestroyWindow(t);  // they belong to the program's window around this page, which may stay open for hours
        if (pending_) setCalibration(kCalIdle, camera_);  // nobody waits for it any more
        return false;
    }
    return false;
}

void Panel::create(HWND dlg, bool window) {
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES};
    InitCommonControlsEx(&icc);
    theme::window(dlg);
    const int width = stacked_ ? kColumn : kWidth, height = stacked_ ? kStackedHeight : kHeight;
    RECT tr = {2, 2, width - 2, height - 2};
    MapDialogRect(dlg, &tr);
    tabs_ = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, tr.left, tr.top,
                            tr.right - tr.left, tr.bottom - tr.top, dlg, (HMENU)(INT_PTR)ID_TABS,
                            (HINSTANCE)GetWindowLongPtrW(dlg, GWLP_HINSTANCE), nullptr);
    SendMessageW(tabs_, WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), FALSE);
    theme::control(tabs_);
    SendMessageW(tabs_, TCM_SETPADDING, 0, MAKELPARAM(12, 4));
    for (int t = 0; t < kOwnTabs; t++) {
        TCITEMW it = {TCIF_TEXT};
        it.pszText = (LPWSTR)kTabNames[t];
        TabCtrl_InsertItem(tabs_, t, &it);
    }
    for (HWND &t : tips_) t = theme::tips(dlg);
    int y = kTop, x = 0, tab = -1, calY = kTop;  // x: column offset
    for (int i = 0; i < kNumRows; i++, y += 13) {
        const Row &r = kRows[i];
        if (r.tab != tab) tab = r.tab, y = kTop, x = 0;
        if (r.newColumn) y = second(tab).y, x = second(tab).x;
        if (r.gapBefore) y += 4;
        if (r.beside) y -= 13;
        if (r.p == &Settings::shadingStrength) calY = y + 15;
        if (r.kind == kCheck) {
            add(dlg, r.tab, L"BUTTON", r.label, BS_AUTOCHECKBOX | WS_TABSTOP, x + (r.p == &Settings::mirror ? 98 : r.p == &Settings::flip ? 152 : 7), y, r.p == &Settings::adjust ? 86 : r.p == &Settings::mirror ? 50 : r.p == &Settings::flip ? 80 : 230, 12, ID_CTRL + i);
            continue;
        }
        add(dlg, r.tab, L"STATIC", r.label, SS_LEFT, x + 7, y + 1, 52, 10, 0);
        const Field &f = fieldOf(r.p);
        if (r.kind == kCombo) {
            HWND cb = add(dlg, r.tab, WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x + 60, y, 172, 120, ID_CTRL + i);
            for (int v = f.min; v <= f.max; v++) SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)r.items[v]);
            y += 1;
            continue;
        }
        HWND tb = add(dlg, r.tab, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, x + 70, y, 120, 12, ID_CTRL + i);
        for (const auto &c : kColours) if (c.p == r.p) theme::colours(tb, c.from, c.middle, c.to);
        add(dlg, r.tab, L"BUTTON", L"\u2212", BS_PUSHBUTTON, x + 60, y, 10, 11, ID_LESS + i);  // no tab stop: the slider has the arrow keys
        add(dlg, r.tab, L"BUTTON", L"+", BS_PUSHBUTTON, x + 190, y, 10, 11, ID_MORE + i);
        int u = unit(r.p), lo = f.min / u, hi = f.max / u;
        SendMessageW(tb, TBM_SETRANGEMIN, FALSE, lo);
        SendMessageW(tb, TBM_SETRANGEMAX, TRUE, hi);
        SendMessageW(tb, TBM_SETPAGESIZE, 0, (hi - lo) / 16 > 1 ? (hi - lo) / 16 : 1);
        SetWindowSubclass(tb, sliderProc, 2, (Settings().*r.p + u / 2) / u);
        add(dlg, r.tab, L"STATIC", L"", SS_RIGHT, x + 200, y + 1, 32, 10, ID_VALUE + i);
        if (r.p == &Settings::shadingStrength) y += 17;  // Calibrate... is under it
    }
    const POINT pr = second(kTabProcessing), pi = second(kTabPicture);
    add(dlg, kTabProcessing, L"BUTTON", L"Calibrate...", BS_PUSHBUTTON | WS_TABSTOP, pr.x + 60, calY, 60, 14, ID_CALIBRATE);
    add(dlg, kTabProcessing, L"STATIC", ownShading(camera_) ? L"Calibrated" : L"Built-in calibration", SS_LEFT, pr.x + 124, calY + 3, 108, 10, ID_STATUS);
    add(dlg, kTabPicture, L"BUTTON", L"Reset adjustments", BS_PUSHBUTTON | WS_TABSTOP, 72, height - 22, 80, 14, ID_RESET);
    add(dlg, kTabPicture, L"STATIC", L"", SS_OWNERDRAW, pi.x + 7, pi.y + 116, 225, height - 26 - pi.y - 116, ID_CURVE);
    add(dlg, kAllOwnTabs, L"BUTTON", L"Defaults", BS_PUSHBUTTON | WS_TABSTOP, 7, height - 22, 60, 14, ID_DEFAULTS);
    if (window) add(dlg, kAllOwnTabs, L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, width - 67, height - 22, 60, 14, IDCANCEL);
    SetWindowPos(tabs_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);  // the pages' controls draw over it
    for (int i = 0; i < kNumRows; i++) {
        const Row &r = kRows[i];
        HWND c = GetDlgItem(dlg, ID_CTRL + i);
        for (const auto &t : kTips)
            if (t.p == r.p) {
                const std::wstring text = std::wstring(t.text) + (r.kind == kSlider ? L"\n\nDouble click or right click: back to the default." : L"");
                theme::tip(tips_[r.tab], c, text.c_str());
                for (HWND under : {tabs_, dlg}) {  // the mouse goes through labels, and controls that are off, to what is behind them
                    RECT at, left = {0, 0, 63, 0};
                    GetWindowRect(c, &at), MapWindowPoints(nullptr, under, (POINT *)&at, 2), MapDialogRect(dlg, &left);
                    if (r.kind != kCheck) at.left -= left.right;
                    theme::tip(tips_[r.tab], under, text.c_str(), &at);
                }
            }
    }
    s_ = settings();
    show(dlg);
    select(0);
    SetTimer(dlg, TIMER_WATCH, 250, nullptr);
}

HWND Panel::add(HWND dlg, int tab, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
    RECT r = {x, y, x + w, y + h};
    MapDialogRect(dlg, &r);  // dialog units, so it scales with the font and DPI
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | style, r.left, r.top, r.right - r.left, r.bottom - r.top, dlg,
                             (HMENU)(INT_PTR)id, (HINSTANCE)GetWindowLongPtrW(dlg, GWLP_HINSTANCE), nullptr);
    SendMessageW(c, WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), FALSE);
    theme::control(c);
    ctl_.push_back({c, tab});
    if (tab == tab_ || (tab == kAllOwnTabs && tab_ < kOwnTabs)) ShowWindow(c, SW_SHOWNA);
    if (tabs_) SetWindowPos(tabs_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return c;
}

int Panel::addTab(const wchar_t *name) {
    int n = TabCtrl_GetItemCount(tabs_);
    TCITEMW it = {TCIF_TEXT};
    it.pszText = (LPWSTR)name;
    TabCtrl_InsertItem(tabs_, n, &it);
    return n;
}

void Panel::warn(int tab, bool on) { theme::warn(tabs_, tab, on); }

void Panel::select(int tab) {
    tab_ = tab;
    TabCtrl_SetCurSel(tabs_, tab);
    for (int t = 0; t < kOwnTabs; t++) SendMessageW(tips_[t], TTM_ACTIVATE, t == tab, 0);
    for (auto &c : ctl_) ShowWindow(c.first, c.second == tab || (c.second == kAllOwnTabs && tab < kOwnTabs) ? SW_SHOWNA : SW_HIDE);
}

void Panel::setCamera(HWND dlg, const std::wstring &camera) {
    if (camera == camera_) return;
    if (pending_) pending_ = 0, setCalibration(kCalIdle, camera_);
    camera_ = camera, haveLive_ = idle_ = false, black_ = white_ = strength_ = 0;
    if (!dlg) return;
    s_ = settings();
    SetDlgItemTextW(dlg, ID_STATUS, ownShading(camera_) ? L"Calibrated" : L"Built-in calibration");
    show(dlg);
}

void Panel::show(HWND dlg) {  // settings -> controls
    for (int i = 0; i < kNumRows; i++) {
        const Row &r = kRows[i];
        HWND c = GetDlgItem(dlg, ID_CTRL + i);
        if (r.kind == kCheck) SendMessageW(c, BM_SETCHECK, s_.*r.p || (r.p == &Settings::compress && squeezedOnly_) ? BST_CHECKED : BST_UNCHECKED, 0);
        else if (r.kind == kCombo) SendMessageW(c, CB_SETCURSEL, s_.*r.p - fieldOf(r.p).min, 0);
        else SendMessageW(c, TBM_SETPOS, TRUE, (s_.*r.p + unit(r.p) / 2) / unit(r.p));
    }
    update(dlg);
}

bool Panel::changed(HWND dlg) {  // controls -> settings, saved
    const Settings was = s_;
    for (int i = 0; i < kNumRows; i++) {
        const Row &r = kRows[i];
        HWND c = GetDlgItem(dlg, ID_CTRL + i);
        if (r.p == &Settings::compress && squeezedOnly_) continue;
        if (r.kind == kCheck) s_.*r.p = SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED;
        else if (r.kind == kCombo) s_.*r.p = fieldOf(r.p).min + (int)SendMessageW(c, CB_GETCURSEL, 0, 0);
        // A slider that automatic mode controls shows the live value: kept while automatic, taken over when switched off.
        else if (enabled(s_, r.p)) s_.*r.p = (int)SendMessageW(c, TBM_GETPOS, 0, 0) * unit(r.p);
    }
    for (auto p : {&Settings::contrast, &Settings::pivot, &Settings::shadows, &Settings::highlights})
        if (s_.*p != was.*p) { linkTone(s_, p); break; }
    saveSettings(s_, camera_);
    update(dlg);
    return true;
}

void Panel::update(HWND dlg) {  // value labels and which controls apply
    for (int id : {ID_DEFAULTS, ID_CALIBRATE, ID_RESET}) EnableWindow(GetDlgItem(dlg, id), !locked_);
    for (int i = 0; i < kNumRows; i++) {
        const Row &r = kRows[i];
        const BOOL on = enabled(s_, r.p) && (!locked_ || r.tab == kTabSound) && !(r.p == &Settings::compress && squeezedOnly_);
        if (r.p == &Settings::hdr) theme::idle(GetDlgItem(dlg, ID_CTRL + i), idle_);
        EnableWindow(GetDlgItem(dlg, ID_CTRL + i), on);
        if (r.kind != kSlider) continue;
        EnableWindow(GetDlgItem(dlg, ID_LESS + i), on), EnableWindow(GetDlgItem(dlg, ID_MORE + i), on);
        int x = s_.*r.p, u = unit(r.p);
        liveValue(r.p, x);
        HWND c = GetDlgItem(dlg, ID_CTRL + i);
        if (r.p == &Settings::exposure) {  // longer ones change nothing in this mode; what is set is kept for the others
            x = (std::min)(x, mostLines_);
            if (SendMessageW(c, TBM_GETRANGEMAX, 0, 0) != mostLines_) SendMessageW(c, TBM_SETRANGEMAX, TRUE, mostLines_);
        }
        if ((int)SendMessageW(c, TBM_GETPOS, 0, 0) != (x + u / 2) / u) SendMessageW(c, TBM_SETPOS, TRUE, (x + u / 2) / u);
        wchar_t v[16];
        if (r.p == &Settings::sharpLimit) swprintf_s(v, L"0.%03d", x);
        else if (r.p == &Settings::gamma || r.p == &Settings::sharpness) swprintf_s(v, L"%d.%02d", x / 100, x % 100);
        else if (r.p == &Settings::kelvin) swprintf_s(v, L"%d K", x);
        else if (r.p == &Settings::contrast) swprintf_s(v, L"%d", x - 100);
        else if (r.p == &Settings::saturation || r.p == &Settings::tone) swprintf_s(v, L"%d %%", x);
        else if (r.p == &Settings::micCutoff) swprintf_s(v, L"%d Hz", x);
        else if (r.p == &Settings::gain || r.p == &Settings::lift) swprintf_s(v, L"%.2fx", r.p == &Settings::gain ? gainOf(x) : x / 100.0);
        else swprintf_s(v, L"%d", x);
        SetDlgItemTextW(dlg, ID_VALUE + i, v);
    }
    InvalidateRect(GetDlgItem(dlg, ID_CURVE), nullptr, FALSE);
}

// Lens shading calibration: here if the camera is free, else by the app streaming from it.
void Panel::calibrate(HWND dlg) {
    if (!theme::ask(dlg, L"Calibrate lens shading", L"Show the camera an even white surface", L"Fill the whole picture with an evenly lit white surface, for example a sheet of white "
                         L"paper held just in front of the lens and facing a lamp or a window.\n\n"
                         L"Keep the camera and the paper still, then press Start.", L"&Start"))
        return;
    SetDlgItemTextW(dlg, ID_STATUS, L"Calibrating...");
    UpdateWindow(dlg);
    auto devs = camerasInOrder();
    if (!camera_.empty()) devs.erase(std::remove_if(devs.begin(), devs.end(), [&](const std::wstring &p) { return cameraOn(cameraId(p)) != camera_; }), devs.end());
    if (devs.empty()) { SetDlgItemTextW(dlg, ID_STATUS, L"No PS3 Eye found"); return; }
    Camera cam;
    if (!cam.open(devs[0])) {  // in use: ask the app that has it
        setCalibration(kCalRequested, camera_);
        pending_ = GetTickCount64();
        return;
    }
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    cam.setSettings(settings());
    int r = -1;
    if (cam.start(640, 60)) {
        ShadingCalibrator cal;
        cal.reset();
        int64_t qpc;
        for (int i = 0; i < 30 + ShadingCalibrator::kFrames; i++) {  // half a second for auto exposure first
            const uint8_t *f = cam.takeFrame(&qpc, 500);
            if (!f) break;
            if (i >= 30) cal.add(f, 640, 480);
        }
        uint16_t map[kShadeN];
        if (cal.frames() == ShadingCalibrator::kFrames && (r = cal.finish(map)) == kCalDone) {
            saveShading(map, camera_);
            s_ = settings();
            s_.shading = 1;
            saveSettings(s_, camera_);
            show(dlg);
        }
    }
    cam.close();
    SetCursor(old);
    if (r < 0) SetDlgItemTextW(dlg, ID_STATUS, L"The camera sent no frames");
    else result(dlg, r);
}

void Panel::result(HWND dlg, int r) {
    SetDlgItemTextW(dlg, ID_STATUS, r == kCalDone        ? L"Calibrated"
                                  : r == kCalTooBright   ? L"Too bright: try with less light"
                                  : r == kCalTooDark     ? L"Too dark: try with more light"
                                                         : ownShading(camera_) ? L"Calibrated" : L"Built-in calibration");
}

// The value the camera uses now for a slider that automatic mode controls; false when it is manual or unknown.
bool Panel::liveValue(int Settings::*p, int &v) const {
    if (p == &Settings::blackPoint || p == &Settings::whitePoint) {
        if (!s_.autoLevels || white_ <= black_) return false;
        v = p == &Settings::blackPoint ? black_ : white_;
        return true;
    }
    if (p == &Settings::denoiseStrength) {
        if (!s_.denoiseAuto || !strength_) return false;
        v = strength_;
        return true;
    }
    if (!haveLive_) return false;
    const Field &f = fieldOf(p);
    int x;
    if (p == &Settings::exposure && s_.autoExposure) x = live_.exposure;
    else if (p == &Settings::gain && s_.autoExposure) x = live_.gain;
    else if (p == &Settings::lift && s_.autoExposure) x = (int)lround(live_.lift * 100);
    else if (live_.green <= 0) return false;
    else if (p == &Settings::kelvin && s_.whiteBalance == kWbAuto) x = AutoControl::kelvinOf(live_.red, live_.green, live_.blue);
    else if (s_.whiteBalance != kWbManual && p == &Settings::red) x = live_.red;
    else if (s_.whiteBalance != kWbManual && p == &Settings::green) x = live_.green;
    else if (s_.whiteBalance != kWbManual && p == &Settings::blue) x = live_.blue;
    else return false;
    v = x < f.min ? f.min : x > f.max ? f.max : x;
    return true;
}

void Panel::scope(HWND dlg, const Scope &s) {
    scope_ = s;
    if (tab_ == kTabPicture) InvalidateRect(GetDlgItem(dlg, ID_CURVE), nullptr, FALSE);
}

void Panel::strength(HWND dlg, int v) {
    if (abs(v - strength_) < 2 && (v || !strength_)) return;  // it is measured anew for every frame
    strength_ = v;
    if (s_.denoiseAuto) update(dlg);
}

void Panel::levels(HWND dlg, int black, int white) {
    if (black == black_ && white == white_) return;
    black_ = black, white_ = white;
    if (s_.autoLevels) update(dlg);
}

void Panel::live(HWND dlg, const Camera::Live &l, int mostLines, bool squeezedOnly) {
    if (squeezedOnly != squeezedOnly_) {
        squeezedOnly_ = squeezedOnly;
        for (int i = 0; i < kNumRows; i++) if (kRows[i].p == &Settings::compress) SetDlgItemTextW(dlg, ID_CTRL + i, squeezedOnly ? L"Less USB data: always on at this frame rate" : kRows[i].label);
        show(dlg);
    }
    const ULONGLONG now = GetTickCount64();
    if (!haveLive_ || l.turn != Camera::kNoTurn || mostLines != mostLines_) turned_ = now;
    const bool idle = s_.hdr && now - turned_ > 1500;
    if (haveLive_ && idle == idle_ && mostLines == mostLines_ && l.exposure == live_.exposure && l.gain == live_.gain && l.lift == live_.lift &&
        l.red == live_.red && l.green == live_.green && l.blue == live_.blue) return;
    live_ = l, mostLines_ = mostLines, idle_ = idle, haveLive_ = true;
    update(dlg);
}

} // namespace ps3eye
