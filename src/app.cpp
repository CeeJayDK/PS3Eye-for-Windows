// PS3 Eye Camera: the settings app. Live preview (also full screen), the camera settings,
// white balance by clicking something white or grey, and the microphone's level, meters and sound test.
// The preview comes from the camera when it is free, else from the app streaming from it
// (the filter shares raw frames, see tasks.h), so settings can be tried while in a call.
#define ISOLATION_AWARE_ENABLED 1
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <dwrite.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <math.h>
#include <stdio.h>
#include "ps3eye.h"
#include "image.h"
#include "panel.h"
#include "soundtest.h"
#include "soundgraph.h"
#include "tasks.h"
#include "darkwindow.h"
#include "theme.h"
#include "app.h"
#include "canvas.h"
#include "names.h"
#include "noisemap.h"
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using namespace ps3eye;

namespace {

enum {
    ID_SOUND_GRAPH = 1999, ID_PREVIEW_ON, ID_PICK, ID_FULL, ID_COPY, ID_STATUS, ID_MIC_VOL, ID_MIC_LESS, ID_MIC_MORE, ID_MIC_SOUND, ID_ABOUT, ID_MIC_LABEL, ID_INFO, ID_METERS, ID_MODE, ID_HIST, ID_HIST_TEXT, ID_DARK, ID_DARK_TEXT, ID_PIXELS, ID_MIC_EFFECT, ID_TEST_REC, ID_TEST_PLAY, ID_TEST_TEXT, ID_TEST_REMOVED, ID_GRAPH_SHOW, ID_GRAPH_LAST = ID_GRAPH_SHOW + SoundGraph::kLanes - 1, ID_CAMERA, ID_NOISE, ID_SLEEP, ID_SLEEP_TEXT, ID_MIC_FIX, ID_RENAME, ID_SHARPENING,
    WM_APP_FRAME = WM_APP + 1, WM_APP_DARK, WM_APP_SLEEP, WM_APP_MIC, WM_APP_WHO, TIMER_MIC = 1, TIMER_CAMERAS, TIMER_SCALE,
};
const wchar_t kTitle[] = L"PS3 Eye Camera";

HINSTANCE g_inst;
HWND g_soundView, g_pick, g_main, g_view, g_panelDlg, g_status, g_micVol, g_micLabel, g_info, g_meters, g_mode, g_hist[2], g_histText[2], g_micLess, g_micMore, g_dark, g_darkText, g_pixels, g_micEffect, g_testRec, g_testPlay, g_testText, g_testRemoved, g_camera, g_noise, g_sleep, g_sleepText, g_micFix, g_rename;
std::mutex g_camLock;
std::wstring g_camId;  // the port (cameraId) of the camera shown and set up here, under g_camLock. Which camera that is: cameraOn
std::wstring g_shownIs;  // cameraOn the shown port: a camera that moves to another port stays the one shown. The window's thread only
void renameShown();
std::wstring shownCamera() { std::lock_guard<std::mutex> lk(g_camLock); return g_camId; }
std::atomic<uint32_t> g_want{640 | 60 << 16};  // the preview's own mode from the mode menu: width | fps << 16
std::atomic<int> g_cut{0};  // rows it leaves out at the top and at the bottom: 60 of 480 for 640 x 360, 40 for 640 x 400, as the driver's do (Processor::showRows). Camera::kNarrow also loses 32 columns on either side
// kShowRest: the dark frames less the bias frames. The Vary views: how much each pixel changes from frame to frame. From kShowBias on the
// camera takes bias frames.
enum { kShowPicture, kShowDark, kShowFlat, kShowVary, kShowBias, kShowRest, kShowBiasVary, kShowBiasNow };
std::atomic<bool> g_histogram{true};  // a tab that shows it is open
std::atomic<bool> g_inputScope{false};  // it is of the picture before the Picture tab's adjustments
std::atomic<int> g_show{kShowPicture};  // the picture, or the camera's noise pattern
std::atomic<bool> g_sharpening{false};   // of the picture only what LumaSharpen adds
Panel g_panel(true);
std::atomic<bool> g_quit{false}, g_previewOn{true};
HANDLE g_video;  // the thread that has the camera

// The attached cameras, by their port, and what to call them ("Camera 1", or the user's own name): under g_camLock, filled by listCameras.
std::vector<std::pair<std::wstring, std::wstring>> g_names;
std::wstring cameraName(const std::wstring &id) {
    std::lock_guard<std::mutex> lk(g_camLock);
    for (const auto &n : g_names) if (n.first == id) return n.second;
    return L"Camera";
}

// ---- Dark frame capture: a thread with the camera to itself, so another camera can be shown and set up meanwhile.
// shortcut: one capture at a time; per-camera threads when someone has many to do.
std::thread g_darkThread;
std::atomic<bool> g_darkStop{false};
std::wstring g_darkId;           // the camera being captured, under g_camLock; empty: none
std::wstring capturing() { std::lock_guard<std::mutex> lk(g_camLock); return g_darkId; }
// The window's thread only: how far it is, and how the last one went.
DarkProgress g_darkAt = {};
std::wstring g_darkRunId, g_darkLast;  // whose; the second is empty once its result was seen
int g_darkResult = kDarkDone;

enum { kTakeDark, kTakeBias, kTakePixels };
std::atomic<int> g_darkKind{kTakeDark};  // dark frames, bias frames, or the pixels on a dim white screen

void darkLoop(std::wstring id, DarkModes modes) {
    Camera cam;
    for (const ULONGLONG until = GetTickCount64() + 3000; !cam.isOpen() && !g_darkStop && GetTickCount64() < until; Sleep(50))  // the preview lets go of it
        for (const auto &p : listDevices()) if (cameraId(p) == id) cam.open(p);
    int r = g_darkStop ? kDarkStopped : kDarkFailed;
    if (cam.isOpen()) {
        cam.setSettings(loadSettings(cameraOn(id)));
        auto tell = [](const DarkProgress &d) {
            PostMessageW(g_main, WM_APP_DARK, d.percent | d.mode << 8 | d.modes << 16, MAKELPARAM(d.width, d.fps));
            return !g_darkStop;
        };
        r = g_darkKind == kTakePixels ? capturePixels(cam, tell) : captureDark(cam, modes, tell, g_darkKind == kTakeBias);
    }
    cam.close();
    { std::lock_guard<std::mutex> lk(g_camLock); g_darkId.clear(); }
    PostMessageW(g_main, WM_APP_DARK, (WPARAM)-1, r);
}

// A mode by what it really gives: "3" is 3.6 frames a second.
std::wstring modeName(int w, int h, int fps) {
    wchar_t t[64];
    swprintf_s(t, L"%d \u00d7 %d at %g fps", w, h, round(Camera::exactRate(w, fps) * 10) / 10);
    return t;
}

// ---- Sleep on USB while nothing uses a camera, to save power; its blue light stays on. For all cameras; driver/usb-sleep.ps1 sets it up.
std::thread g_sleepThread;
std::atomic<bool> g_sleepBusy{false};

// Runs a script of ours from the driver folder with administrator rights. 0: done, 1: went wrong, 2: the rights were declined.
DWORD runAsAdmin(const wchar_t *script, const std::wstring &more) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    *wcsrchr(exe, L'\\') = 0;
    const std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + std::wstring(exe) + L"\\driver\\" + script + L"\"" + more;
    wchar_t ps[MAX_PATH];  // by its full path: never one that lies somewhere else
    GetSystemDirectoryW(ps, MAX_PATH);
    wcscat_s(ps, L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    SHELLEXECUTEINFOW x = {sizeof x, SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI, g_main, L"runas", ps, args.c_str(), nullptr, SW_HIDE};
    DWORD code = 1;
    if (!ShellExecuteExW(&x)) code = GetLastError() == ERROR_CANCELLED ? 2 : 1;
    else if (x.hProcess) WaitForSingleObject(x.hProcess, INFINITE), GetExitCodeProcess(x.hProcess, &code), CloseHandle(x.hProcess);
    return code;
}

void sleepLoop(bool on) {
    const DWORD code = runAsAdmin(L"usb-sleep.ps1", on ? L"" : L" -Off");
    g_sleepBusy = false;
    PostMessageW(g_main, WM_APP_SLEEP, code, 0);
}

// ---- Fix the microphone: Windows could not start it, or its sound stands still (Camera::soundStuck). driver/fix-mic.ps1 does the rest.
std::thread g_fixThread;
std::atomic<bool> g_fixBusy{false}, g_micStuck{false};  // the second: the shown camera's
std::atomic<bool> g_noPicture{false};                   // likewise
int g_fixFailed = 0;                                    // as runAsAdmin

void fixLoop(bool setUp) {  // setUp: it works, but is new to Windows (another USB port), so without our clean-up and name
    std::wstring silent;
    for (const auto &p : listDevices()) {
        Camera cam;
        for (const ULONGLONG until = GetTickCount64() + 2000; !cam.open(p) && GetTickCount64() < until;) Sleep(50);  // the preview lets go of it
        if (!setUp && cam.isOpen() && cam.soundStuck()) cam.restartOnWake(), silent += (silent.empty() ? L"" : L",") + cameraId(p);
    }
    silent.erase(std::remove_if(silent.begin(), silent.end(), [](wchar_t c) { return !iswxdigit(c) && c != L'&' && c != L','; }), silent.end());  // it goes on a command line
    const DWORD code = setUp ? runAsAdmin(L"mic-effect.ps1", L"") : runAsAdmin(L"fix-mic.ps1", silent.empty() ? L"" : L" -Silent \"" + silent + L"\"");
    { std::lock_guard<std::mutex> lk(g_camLock); g_darkId.clear(); }
    g_micStuck = g_fixBusy = false;  // the preview looks again
    PostMessageW(g_main, WM_APP_MIC, code, 1);
}

void showMicVolume();

void showSleep(int result = -1) {  // 1: went wrong, 2: administrator rights declined, 3: done, -1: nothing new
    static int failed;
    if (result >= 0) failed = result;
    const auto all = listDevices();
    const auto may = std::count_if(all.begin(), all.end(), [](const std::wstring &p) { return sleepAllowed(cameraId(p)); });
    SendMessageW(g_sleep, BM_SETCHECK, !may ? BST_UNCHECKED : BST_CHECKED, 0);
    EnableWindow(g_sleep, !g_sleepBusy && !all.empty() && capturing().empty());
    SetWindowTextW(g_sleepText, g_sleepBusy ? L"Waiting for Windows..."
        : failed == 1 ? L"That didn't go right. See usb-sleep.log in the install folder."
        : failed == 3 ? L"Now unplug all PS3 Eyes and plug them in again: it takes effect then."
        : failed == 2 ? L"Not changed: it needs administrator rights."
        : may && may < (int)all.size() ? L"Not every camera has it yet: untick this and tick it again."
        : may ? L"Asleep they use less power; the blue light stays on. If one doesn't wake, unplug it and plug it in again."
        : L"They use less power then; the blue light stays on.");
}

// ---- Which camera is which (Camera::recognise): for those plugged in since, or the first time after the PC started or slept.
std::thread g_whoThread;
std::atomic<bool> g_whoBusy{false};

void whoLoop() {
    for (const auto &p : listDevices()) {
        bool sure = false;
        for (const ULONGLONG until = GetTickCount64() + 1500; !g_quit && (cameraOn(cameraId(p), &sure), !sure) && GetTickCount64() < until; Sleep(50)) {
            Camera cam;
            if (cam.open(p)) { cam.recognise(); break; }  // else an app has it, and that looks by itself
        }
    }
    g_whoBusy = false;
    PostMessageW(g_main, WM_APP_WHO, 0, 0);
}

void startDark(const std::wstring &id, const DarkModes &modes, int kind) {
    if (g_darkThread.joinable()) g_darkThread.join();  // the last one, long done
    g_darkStop = false, g_darkKind = kind, g_darkAt = {}, g_darkLast.clear();
    { std::lock_guard<std::mutex> lk(g_camLock); g_darkId = g_darkRunId = id; }
    g_darkThread = std::thread(darkLoop, id, modes);
}

// Bias frames by itself, for the modes of the shown camera that have neither those nor dark frames. Once per camera while the app
// runs, so that Stop, or an app that has the camera, is not answered with another try.
void biasIfNone() {
    static std::vector<std::wstring> tried;
    const std::wstring id = shownCamera();
    bool sure;
    const std::wstring camera = cameraOn(id, &sure);
    if (id.empty() || !sure || g_fixBusy || !capturing().empty() || std::count(tried.begin(), tried.end(), camera)) return;
    const DarkModes modes = biasModes(camera);
    if (modes.empty()) return;
    tried.push_back(camera);
    startDark(id, modes, kTakeBias);
}

// The dark frame lines: first the camera shown, then news of another one. Its settings are locked during its capture.
void showDark() {
    const std::wstring shown = shownCamera(), busy = capturing();
    const bool here = !busy.empty() && busy == shown;
    wchar_t t[400], more[160] = L"";
    const bool px = g_darkKind == kTakePixels;
    const wchar_t *why = g_darkResult == kDarkUnsteady ? L"the light changed. Keep the screen on and cover the camera"
                       : g_darkResult == kDarkUneven   ? L"it is not even. Clean the screen and lay the lens flat on it"
                       : g_darkResult == kDarkTooDark  ? L"too dark. Make the screen a little brighter"
                       : g_darkResult == kDarkTooBright && px ? L"too bright. Turn the screen's brightness all the way down, or show a grey"
                       : g_darkResult == kDarkTooBright ? L"light got in. Cover the lens completely and try again"
                       : g_darkResult == kDarkFailed    ? L"could not capture. Is another app using the camera?"
                       : g_darkResult == kDarkStopped   ? L"capture stopped" : L"capture finished";
    const std::wstring name = cameraName(shown), camera = cameraOn(shown);
    const int n = darkCount(camera), b = darkCount(camera, true);
    const bool bad = g_darkKind != kTakeBias && g_darkLast == shown && g_darkResult != kDarkDone && g_darkResult != kDarkStopped;
    if (here && g_fixBusy) swprintf_s(t, L"%s: its microphone is being repaired", name.c_str());
    else if (here && g_darkKind == kTakeBias) swprintf_s(t, L"%s: learning its stripes and specks by itself, %d %%. The lens can stay open; it takes up to three minutes, once.", name.c_str(), g_darkAt.percent);
    else if (here && !g_darkAt.modes) swprintf_s(t, L"%s: starting...", name.c_str());
    else if (here && px) swprintf_s(t, L"%s: capturing flat frames, %d %%. Leave it on the screen, and keep the screen on.", name.c_str(), g_darkAt.percent);
    else if (here) swprintf_s(t, L"%s: %d %%, mode %d of %d (%s). Settings are locked until it is done.", name.c_str(), g_darkAt.percent,
                              g_darkAt.mode, g_darkAt.modes, modeName(g_darkAt.width, g_darkAt.width * 3 / 4, g_darkAt.fps).c_str());
    else if (bad) swprintf_s(t, L"%s: %s", name.c_str(), why);
    else if (n) swprintf_s(t, L"%s: saved for %d modes%s", name.c_str(), n, g_darkLast == shown && g_darkResult == kDarkStopped ? L" (stopped)" : L"");
    else if (b) swprintf_s(t, L"%s: none captured yet. Until then bias frames, which the app took by itself for %d modes, take a part away", name.c_str(), b);
    else swprintf_s(t, L"%s: none captured yet; the pattern that every PS3 Eye has is taken away where it is known", name.c_str());
    if (!busy.empty() && !here && !g_fixBusy) swprintf_s(more, L"\n%s: capturing, %d %%", cameraName(busy).c_str(), g_darkAt.percent);
    else if (busy.empty() && g_darkKind != kTakeBias && !g_darkLast.empty() && g_darkLast != shown) swprintf_s(more, L"\n%s: %s", cameraName(g_darkLast).c_str(), why);
    if (!here && !bad && !*more) wcscat_s(t, hasPixels(camera) ? L"\nIts flat frames are saved" : L"\nNo flat frames captured yet");
    wcscat_s(t, more);
    SetWindowTextW(g_darkText, t);
    SetWindowTextW(g_dark, here && !g_fixBusy ? L"Stop" : L"Capture dark frames...");
    EnableWindow(g_dark, !g_fixBusy && (busy.empty() || here));
    EnableWindow(g_pixels, !g_fixBusy && busy.empty() && !shown.empty());
    EnableWindow(g_mode, !here), EnableWindow(g_pick, !here);
    g_panel.lock(g_panelDlg, here);
    showSleep();
}

// The camera picked in the menu, or the first if it isn't there; empty: none attached.
std::wstring shownPath() {
    const std::wstring id = shownCamera();
    const auto all = listDevices();
    for (const auto &p : all) if (cameraId(p) == id) return p;
    return all.empty() ? L"" : all[0];
}

// ---- Video: a worker thread gets frames (own camera or shared), processes them, posts them.
struct Picture {
    std::mutex lock;
    std::vector<uint32_t> bgrx;  // newest processed frame, BGRX
    int w = 0, h = 0, cut = 0;  // cut: rows of the camera's picture left out above (and below)
    std::wstring status;
    Camera::Live live = {};  // what the camera uses now
    bool haveLive = false;
    double stacked = 0;  // frames the noise filter averages
    int strength = 0;    // Processor::strength
    int fps = 0;
    std::wstring source;     // the app streaming from the camera; empty: this app's own preview
    int black = 0, white = 0;  // the levels in use (Processor::levels)
    Scope scope;             // the finished picture's (every 2nd pixel and row); lo and hi leave out the 0.01 % extremes (hot pixels)
    double blown = 0;        // share of the camera's own values that are at the top
} g_pic;

// Click-to-neutral: the point (in picture pixels) and how many correction rounds are left.
std::atomic<int> g_pickX{-1}, g_pickY{-1}, g_pickRounds{0};
bool g_picking = false;

// `keep`: the answer to something the user did, which stays for a while instead of the usual text.
void setStatus(const std::wstring &s, bool keep = false) {
    static ULONGLONG until;
    std::lock_guard<std::mutex> lk(g_pic.lock);
    const ULONGLONG now = GetTickCount64();
    if (!keep && now < until) return;
    if (keep) until = now + 8000;
    if (g_pic.status != s) {
        g_pic.status = s;
        PostMessageW(g_main, WM_APP_FRAME, 1, 0);
    }
}

// The mean colour of the processed picture around (x, y); false if it is clipped there.
bool sampleAt(const std::vector<uint8_t> &bgr, int w, int h, int x, int y, double rgb[3]) {
    double sum[3] = {};
    int n = 0, clipped = 0;
    for (int yy = y - 6; yy <= y + 6; yy++)
        for (int xx = x - 6; xx <= x + 6; xx++) {
            if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
            const uint8_t *p = &bgr[((size_t)yy * w + xx) * 3];
            for (int c = 0; c < 3; c++) sum[c] += p[2 - c], clipped += p[2 - c] >= 250;
            n++;
        }
    if (!n) return false;
    for (int c = 0; c < 3; c++) rgb[c] = sum[c] / n;
    return clipped * 10 < n * 3 && rgb[1] > 8 && rgb[0] > 1 && rgb[2] > 1;  // neutralStep divides by them
}

// One correction round: the sensor gains move so the spot's red and blue meet its green.
// The gains aren't exactly linear, so a few rounds with fresh frames in between.
void neutralStep(const std::vector<uint8_t> &bgr, int w, int h, const Camera::Live *live, const std::wstring &camera) {
    int x = g_pickX, y = g_pickY;
    double m[3];
    if (!sampleAt(bgr, w, h, x, y, m)) {
        g_pickRounds = 0;
        setStatus(L"That spot is too bright or too dark: pick a white or grey spot that isn't blown out");
        return;
    }
    Settings s = loadSettings(camera);
    double r = s.red, g = s.green, b = s.blue;
    if (s.whiteBalance != kWbManual && live) r = live->red, g = live->green, b = live->blue;
    double er = m[1] / m[0], eb = m[1] / m[2];
    if (fabs(er - 1) < 0.015 && fabs(eb - 1) < 0.015 && s.whiteBalance == kWbManual) {
        g_pickRounds = 0;
        setStatus(L"White balance set from the spot you picked");
        return;
    }
    r *= er, b *= eb;
    double top = r > g ? r : g;
    top = b / Camera::kBlueBoost > top ? b / Camera::kBlueBoost : top;
    if (top > 255) r *= 255 / top, g *= 255 / top, b *= 255 / top;  // where the gains top out
    s.whiteBalance = kWbManual;
    s.red = (int)lround(r < 1 ? 1 : r), s.green = (int)lround(g < 1 ? 1 : g), s.blue = (int)lround(b < 1 ? 1 : b);
    saveSettings(s, camera);
    if (--g_pickRounds == 0) setStatus(L"White balance set from the spot you picked");
}

// ---- The camera's noise pattern as a picture: the saved dark frames, or bias frames, which are the shortest exposure (one row), so
// what they show is the electronics' own and the lens can stay open. Grey is no error; brighter and darker is amplified.
// Makes `bgr` of it; returns how strong the pattern is, in codes of 255. Each colour's own level is taken out, and what is far
// stronger than the pattern, light in the scene, doesn't count.
template <class T> double drawPattern(const std::vector<T> &v, int w, int h, double scale, std::vector<uint8_t> &bgr, double &amp) {
    double mean[4] = {}, sq = 0;
    auto at = [&](int x, int y) { return (y & 1) * 2 + (x & 1); };
    std::vector<float> some;
    for (int c = 0; c < 4; c++) {
        some.clear();
        for (int y = c / 2; y < h; y += 4) for (int x = c % 2; x < w; x += 2) some.push_back((float)(v[(size_t)y * w + x] * scale));
        mean[c] = middle(some);
    }
    some.clear();
    for (int y = 0; y < h; y++) for (int x = y % 7; x < w; x += 7) some.push_back((float)fabs(v[(size_t)y * w + x] * scale - mean[at(x, y)]));
    const double most = 15 * middle(some) + 0.1;
    size_t n = 1;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (const double d = v[(size_t)y * w + x] * scale - mean[at(x, y)]; fabs(d) < most) sq += d * d, n++;
    const double strength = sqrt(sq / n);
    amp = (std::min)(640.0, 32 / (std::max)(strength, 0.01));
    bgr.resize((size_t)w * h * 3);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const double g = 128 + (v[(size_t)y * w + x] * scale - mean[at(x, y)]) * amp;
            uint8_t *p = &bgr[((size_t)y * w + x) * 3];
            p[0] = p[1] = p[2] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
        }
    return strength;
}

void videoLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    PreviewReader reader;
    bool shared = reader.create();
    Camera cam;
    FrameTasks tasks(false);
    Processor proc;
    SettingsWatch watch;
    Settings s;
    bool plain = false;      // warmth and tint left out while a white spot is measured, or it would undo them
    auto look = [&] {
        Settings v = s;
        if (plain) v.warmth = v.tint = 0;
        proc.set(v);
    };
    tidyDark();
    std::vector<uint8_t> raw, bgr;
    std::wstring app, shown, camera;  // shown: the port; camera: cameraOn that, whose settings these are
    int showing = kShowPicture, biasGain = 0, usedLines = 0;  // usedLines: the exposure before the bias frames
    Bias bias;
    std::wstring biasOf;     // camera and mode
    std::vector<float> rest;
    DarkMaps dark;
    std::wstring darkOf;     // which are loaded: camera and mode
    std::vector<int16_t> off;
    auto loadDarkOf = [&](int w, int fps) {  // false: none saved
        const std::wstring camera = cameraOn(shown), of = camera + L"/" + std::to_wstring(w) + L"/" + std::to_wstring(fps) + L"/" + std::to_wstring(darkCount(camera));
        if (of != darkOf && (darkOf = of, !loadDark(camera, w, fps, dark))) dark = DarkMaps();
        return !dark.fixed.empty() && !dark.bias;
    };
    std::vector<int8_t> flatsBy;
    std::wstring flatsOf;
    auto loadFlatsOf = [&](int w) {  // false: none saved
        const std::wstring camera = cameraOn(shown), of = camera + L"/" + std::to_wstring(w) + L"/" + std::to_wstring(GetTickCount64() / 2000);  // now and then again: new ones may have been captured
        if (of != flatsOf) {
            flatsOf = of, flatsBy.clear();
            if (std::vector<int8_t> flats; loadPixels(camera, flats)) spreadPixels(flats, w, flatsBy);
        }
        return !flatsBy.empty();
    };
    // The settings for the camera: for bias frames one row, no amplifying of single colours, no dark frames taken away.
    auto camSettings = [&] {
        Settings v = s;
        if (showing >= kShowBias) v.autoExposure = v.darkFrame = 0, v.exposure = 1, v.gain = biasGain, v.lift = 100, v.keepBright = v.hdr = 0, v.whiteBalance = kWbManual, v.red = v.green = v.blue = 128;
        return v;
    };
    // With the rows that see no light: only for the views of the bias frames alone, the dark frames don't have those rows.
    auto wantsWhole = [&] { return (g_want & 0xFFFF) == 640 && (showing == kShowBias || showing == kShowBiasVary || showing == kShowBiasNow); };
    auto sharpening = [&] { return g_sharpening && g_pickRounds <= 0; };  // picking a white spot needs the picture's colours
    auto sharpeningText = [&]() -> std::wstring {
        return s.sharpen && s.adjust ? L"Only what LumaSharpen adds, 4 times as strong: grey is no change. Other apps get the normal picture." : L"LumaSharpen is off, so this is the normal picture.";
    };
    auto newSettings = [&] {
        camera = cameraOn(shown);  // recognising it also changes the registry, and so comes by here
        s = loadSettings(camera);
        look();
        uint16_t map[kShadeN];
        proc.setShading(loadShading(map, camera) ? map : nullptr);
        if (cam.isOpen()) cam.setSettings(camSettings());
        tasks.settingsChanged(camera);
    };
    newSettings();
    tasks.begin(nullptr, proc, camera);
    int pw = 0, ph = 0, settle = 0;
    ULONGLONG soundCheck = 0, nextTry = 0, lastShared = 0, lastFrame = 0;
    bool broke = false;  // the camera stopped by itself
    while (!g_quit) {
        if (WaitForSingleObject(watch.event(), 0) == WAIT_OBJECT_0) {
            watch.rearm();
            newSettings();
        }
        if (const std::wstring id = shownCamera(); id != shown) {  // another camera picked in the menu
            shown = id, nextTry = lastShared = 0, broke = false;
            tasks.end(proc);
            cam.close();
            reader.want(id);
            newSettings();
            tasks.begin(nullptr, proc, camera);  // each camera goes on where it was
        }
        if (!shown.empty() && shown == capturing()) {  // darkLoop has it
            if (cam.isOpen()) tasks.end(proc);
            cam.close();
            nextTry = lastShared = 0;
            {
                std::lock_guard<std::mutex> lk(g_pic.lock);
                g_pic.w = g_pic.h = g_pic.fps = 0, g_pic.haveLive = false;
            }
            setStatus(g_fixBusy ? L"Repairing the microphone of " + cameraName(shown) + L"..." : g_darkKind == kTakePixels ? L"Capturing the flat frames of " + cameraName(shown) + L": leave it on the white screen."
                                 : g_darkKind == kTakeBias ? L"Learning the noise pattern of " + cameraName(shown) + L", once. The picture is back in a minute and a half, or with Stop on the Processing tab."
                                 : L"Capturing dark frames of " + cameraName(shown) + L": keep its lens covered. You can pick another camera meanwhile.");
            PostMessageW(g_main, WM_APP_FRAME, 0, 0);
            Sleep(100);
            continue;
        }
        if (!g_previewOn) {
            if (cam.isOpen()) tasks.end(proc), cam.close();
            { std::lock_guard<std::mutex> lk(g_pic.lock); g_pic.fps = 0; }  // the last picture stays, but nothing of it is live
            setStatus(L"Preview paused: other apps can use the camera");
            Sleep(100);
            continue;
        }
        if (g_whoBusy && !cam.isOpen()) {
            setStatus(L"Looking which camera is which...");
            Sleep(20);
            nextTry = 0;
            continue;
        }
        // Own the camera only when no app streams from it (no shared frames lately).
        if (!cam.isOpen() && GetTickCount64() >= nextTry && GetTickCount64() - lastShared > 1500) {
            nextTry = GetTickCount64() + 2000;
            const auto path = shownPath();
            if (path.empty()) broke = false, setStatus(L"No PS3 Eye found: is it plugged in?");
            else if (cam.open(path)) {
                lastFrame = broke ? lastFrame : GetTickCount64(), broke = false, cam.whole = false;
                cam.recognise();
                cam.setSettings(camSettings());
                tasks.begin(&cam, proc, cam.camera(), g_want & 0xFFFF, g_want >> 16);
                if (!cam.start(g_want & 0xFFFF, g_want >> 16)) cam.close();
                soundCheck = GetTickCount64() + 1000;
            }
        }
        const uint32_t want = g_want;
        const int wantW = want & 0xFFFF, wantFps = wantsWhole() ? std::min((int)(want >> 16), wantW == 320 ? 375 : 135) : want >> 16;  // the whole sensor is never compressed
        if (cam.isOpen() && (cam.askedWidth() != wantW || cam.whole != wantsWhole() || cam.fps() != Camera::rateFor(wantW, wantFps)))
            if (tasks.begin(&cam, proc, cam.camera(), wantW, wantFps), cam.whole = wantsWhole(); !cam.start(wantW, wantFps)) cam.close();  // another mode picked in the menu
        int w, h, fps = 0;
        bool narrow = cam.isOpen() && cam.askedWidth() == Camera::kNarrow;
        Camera::Live live = {}, *lv = nullptr;
        uint64_t id = 0;
        if (cam.isOpen()) {
            int64_t q;
            const uint8_t *f = cam.takeFrame(&q, 200, &id);
            if (!f) {
                if (cam.dead()) cam.close(), broke = true;  // opened anew above; the message below comes if that doesn't help
                else if (GetTickCount64() - lastFrame > 4000) g_noPicture = true, setStatus(L"The camera sends no picture: unplug it and plug it in again");
                continue;
            }
            lastFrame = GetTickCount64(), g_noPicture = false;
            w = cam.width(), h = cam.height(), fps = cam.fps();
            raw.assign(f, f + (size_t)w * h);
            live = cam.live(), lv = &live;
            if (const int now = g_show; now != showing) {
                if (showing < kShowBias) biasGain = live.gain, usedLines = live.exposure;
                showing = now;
                cam.setSettings(camSettings());
            }
            if (cam.whole != wantsWhole()) continue;  // of the size before
            if (showing < kShowBias) tasks.frame(f, w, h, fps, &cam);  // automatic exposure and white balance
            if (showing == kShowPicture) setStatus(sharpening() ? sharpeningText() : L"Showing the camera. Other apps can't use it while this preview runs.");
        } else if (shared && reader.read(raw, w, h, fps, app, live, 200)) {
            lastShared = GetTickCount64(), id = reader.id(), narrow = reader.narrow();
            if (live.green > 0) lv = &live;  // the streaming app's values
            showing = g_show < kShowBias ? g_show.load() : kShowPicture;
            if (g_show >= kShowBias) setStatus(L"Bias frames need the camera to themselves: close " + app + L" first");
            else if (showing == kShowPicture) setStatus(sharpening() ? sharpeningText() : L"Showing the picture " + app + L" gets from the camera");
        } else {
            if (GetTickCount64() - lastShared > 1500 && !listDevices().empty() && GetTickCount64() < nextTry)
                setStatus(L"The camera is in use by an app that doesn't share its picture");
            continue;
        }
        if (showing == kShowPicture && (w != pw || h != ph)) proc.configure(w, h), pw = w, ph = h;
        if (cam.isOpen() && soundCheck && GetTickCount64() >= soundCheck) {
            soundCheck = 0;
            if (const bool stuck = cam.soundStuck(); g_micStuck.exchange(stuck) != stuck) PostMessageW(g_main, WM_APP_MIC, 0, 0);
        }
        proc.setLight(AutoControl::bandPeriod(s, w, fps), w == 320 ? 278 : 510, fps);  // per frame: the source's mode may change
        follow(proc, live);
        if (plain != (g_pickRounds > 0)) plain = !plain, look();
        bgr.resize((size_t)w * h * 3);
        if (showing == kShowPicture && !(biasOf + darkOf + flatsOf).empty()) {  // the pattern views are closed: up to 10 MB
            bias = Bias(), dark = DarkMaps(), biasOf = darkOf = flatsOf = L"";
            rest = std::vector<float>(), off = std::vector<int16_t>(), flatsBy = std::vector<int8_t>();
        }
        wchar_t words[240];
        double amp = 1;
        if (showing >= kShowVary) {
            const bool own = showing < kShowBias;  // the picture's
            const std::wstring of = shown + L"/" + std::to_wstring(w) + L"/" + std::to_wstring(h) + L"/" + std::to_wstring(fps) + (own ? L"/own" : L"");
            if (of != biasOf) biasOf = of, bias = Bias(), bias.most = own ? 128 : 1024;  // the picture's changes: things move
        }
        if (showing == kShowVary) {
            if (live.turn == Camera::kShort) continue;  // two exposures would differ
            bias.add(raw.data(), raw.size());
            if (bias.n < 8 || bias.n % (std::max)(1, fps / 8)) continue;
            float usual[3];
            drawVariation(bias, w, bgr, usual);
            swprintf_s(words, L"Usual change (dark grey): red %.2f, green %.2f, blue %.2f codes, over %d frames. Brighter: more.", usual[0], usual[1], usual[2], bias.n);
            setStatus(words);
        } else if (showing == kShowDark) {
            if (!loadDarkOf(w, fps)) {
                bgr.assign((size_t)w * h * 3, 128);
                setStatus(L"No dark frames saved for this camera and mode yet");
            } else {
                off.resize((size_t)w * h);
                darkOffsetsFor(dark, live.gain | 128ull << 8 | 128ull << 16 | 128ull << 24 | (uint64_t)live.exposure << 32, off.data());
                const double strength = drawPattern(off, w, h, 1 / 64.0, bgr, amp);
                swprintf_s(words, L"The saved dark frames at the gain now (%.1fx): this pattern of %.2f codes is taken away. Shown %.0f times stronger.", gainOf(live.gain), strength, amp);
                setStatus(words);
            }
        } else if (showing == kShowFlat) {
            if (!loadFlatsOf(w)) {
                bgr.assign((size_t)w * h * 3, 128);
                setStatus(L"No flat frames saved for this camera yet");
            } else {
                const int level = 4;  // of kPixelLight, after none: where the pattern is about at its strongest
                rest.resize((size_t)w * h);
                for (size_t i = 0; i < rest.size(); i++) rest[i] = flatsBy[i * (kPixelLevels + 1) + level] / 32.0f;
                const double strength = drawPattern(rest, w, h, 1, bgr, amp);
                swprintf_s(words, L"The saved flat frames: this pattern of %.2f codes is taken away in dim light. Shown %.0f times stronger.", strength, amp);
                setStatus(words);
            }
        } else if (showing >= kShowBias) {
            int masked = 0;
            if (cam.whole) for (int i = 2 * w; i < 3 * w; i++) masked += raw[i];
            const bool settled = masked < 200 * w;  // else the sensor is still finding its black
            if (!settled) setStatus(L"The sensor is finding its black level: about two seconds");
            if (live.exposure != 1 || live.gain != biasGain || !settled) continue;
            bias.add(raw.data(), raw.size());
            const bool draw = bias.n == 1 || bias.n % (std::max)(1, fps / 8) == 0;  // the mean hardly changes from frame to frame
            if (!draw) continue;
            if (showing == kShowRest) {  // the electronics add the same to both, so what is left grows with the exposure: the sensor's own
                if (!loadDarkOf(w, fps)) {
                    bgr.assign((size_t)w * h * 3, 128);
                    swprintf_s(words, L"No dark frames saved for this camera and mode yet");
                } else {
                    off.resize((size_t)w * h), rest.resize((size_t)w * h);
                    darkOffsetsFor(dark, biasGain | 128ull << 8 | 128ull << 16 | 128ull << 24 | (uint64_t)usedLines << 32, off.data());
                    const double all = drawPattern(off, w, h, 1 / 64.0, bgr, amp);
                    for (size_t i = 0; i < rest.size(); i++) rest[i] = off[i] / 64.0f - bias.sum[i] / 64.0f / bias.n;
                    const double strength = drawPattern(rest, w, h, 1, bgr, amp);
                    swprintf_s(words, L"Dark minus bias frames at gain %.1fx, mean of %d: %.2f of %.2f codes are left, %.2f of it noise that more frames remove. Shown %.0f times stronger.",
                               gainOf(biasGain), bias.n, strength, all, bias.noise() / sqrt((double)bias.n), amp);
                }
            } else if (showing == kShowBiasVary) {
                float usual[3];
                drawVariation(bias, w, bgr, usual);
                swprintf_s(words, L"Gain %.1fx, usual (dark grey): red %.2f, green %.2f, blue %.2f codes, over %d frames. Brighter: more.", gainOf(biasGain), usual[0], usual[1], usual[2], bias.n);
            } else if (showing == kShowBiasNow) {
                rest.resize((size_t)w * h);
                for (size_t i = 0; i < rest.size(); i++) rest[i] = Camera::linear(raw[i]) / 64.0f - bias.sum[i] / 64.0f / bias.n;
                const double strength = drawPattern(rest, w, h, 1, bgr, amp);
                swprintf_s(words, L"One bias frame at gain %.1fx less the mean of %d: this moment's noise, %.2f codes. Shown %.0f times stronger.", gainOf(biasGain), bias.n, strength, amp);
            } else {
                const double strength = drawPattern(bias.sum, w, h, 1 / 64.0 / bias.n, bgr, amp);
                swprintf_s(words, L"Bias frames at gain %.1fx, mean of %d: pattern %.2f codes, noise of one frame %.2f. Shown %.0f times stronger.", gainOf(biasGain), bias.n, strength, bias.noise(), amp);
            }
            setStatus(words);
        } else proc.onlySharpening = sharpening(), proc.begin(Format::RGB24, bgr.data(), false, id), proc.rows(raw.data(), h);
        if (!showing && proc.half()) continue;
        Scope sc;
        int blown = 0;
        const bool counted = g_histogram, input = g_inputScope && !showing;
        const int part = input ? 16 : 4;  // of the pixels, how few are counted
        if (counted && input) memcpy(sc.n, proc.given(), sizeof sc.n);
        for (int y = 0; counted && y < h; y += 2) {
            if (!input) for (const uint8_t *p = &bgr[(size_t)y * w * 3], *e = p + w * 3; p < e; p += 6) sc.n[0][p[2]]++, sc.n[1][p[1]]++, sc.n[2][p[0]]++;
            for (int x = 0; x < w; x++) blown += raw[(size_t)y * w + x] == 255 || raw[(size_t)(y + 1) * w + x] == 255;
        }
        if (counted) {
            const uint32_t skip = (uint32_t)(w * h / part * 3 / 10000);
            auto all = [&](int i) { return sc.n[0][i] + sc.n[1][i] + sc.n[2][i]; };
            uint32_t c = 0;
            while (sc.lo < 255 && (c += all(sc.lo)) <= skip) sc.lo++;
            for (c = 0, sc.hi = 255; sc.hi > 0 && (c += all(sc.hi)) <= skip;) sc.hi--;
        }
        if (g_pickRounds > 0 && ++settle >= 8) settle = 0, neutralStep(bgr, w, h, lv, camera);  // a few frames per round
        {
            // Only what is shown is cut: automatic exposure, the histogram and the pattern views go by the whole picture.
            const int cut = cam.isOpen() && h == 480 && showing == kShowPicture ? g_cut.load() : 0;
            const int side = narrow && showing == kShowPicture ? (w - Camera::kNarrow) / 2 : 0, cols = w - 2 * side;  // another app's too
            std::lock_guard<std::mutex> lk(g_pic.lock);
            g_pic.bgrx.resize((size_t)cols * (h - 2 * cut));
            const uint8_t *p = bgr.data() + ((size_t)cut * w + side) * 3;
            for (size_t i = 0; i < g_pic.bgrx.size(); i++, p += (i + 1) % cols ? 3 : 3 + side * 6) g_pic.bgrx[i] = p[0] | p[1] << 8 | p[2] << 16 | 0xFF000000u;
            g_pic.w = cols, g_pic.h = h - 2 * cut, g_pic.cut = cut;
            g_pic.haveLive = lv != nullptr, g_pic.stacked = proc.stacked(), g_pic.strength = proc.strength();
            proc.levels(g_pic.black, g_pic.white);
            if (lv) g_pic.live = *lv;
            g_pic.fps = fps, g_pic.source = cam.isOpen() ? L"" : app;
            if (counted) g_pic.scope = sc;
            if (counted && live.turn != Camera::kLong) g_pic.blown = blown / (w * h / 2.0);
        }
        PostMessageW(g_main, WM_APP_FRAME, 0, 0);
    }
    tasks.end(proc);
    cam.close();
    CoUninitialize();
}

// ---- The preview view, letterboxed: drawn by drawLoop.
bool g_full;
UINT g_dpi;                      // of the display when the window was made
bool g_again = false, g_max;     // start again at the end: where the window was, and its tab
RECT g_spot;
int g_tab;
WINDOWPLACEMENT g_place = {sizeof g_place};

D2D1_RECT_F pictureRect(float cw, float ch, int w, int h) {
    float s = w && h ? std::min(cw / w, ch / h) : 1;
    float dw = w * s, dh = h * s;
    return D2D1::RectF((cw - dw) / 2, (ch - dh) / 2, (cw + dw) / 2, (ch + dh) / 2);
}

HANDLE g_redraw = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // the preview has something new to show

void toggleFull() {
    HWND hwnd = g_main;
    g_full = !g_full;
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE);
    if (g_full) {
        MONITORINFO mi = {sizeof mi};
        GetWindowPlacement(hwnd, &g_place);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &g_place);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    SendMessageW(hwnd, WM_SIZE, 0, 0);
}

// The picture as the preview has it, all settings included, to the clipboard.
void copyPicture() {
    const wchar_t *said = L"The picture could not be copied.";
    HGLOBAL mem = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_pic.lock);
        const int w = g_pic.w, h = g_pic.h, row = (w * 3 + 3) & ~3;
        if (!w || g_pic.bgrx.size() < (size_t)w * h) said = L"There is no picture to copy.";
        else if ((mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + (size_t)row * h)) != nullptr) {
            uint8_t *p = (uint8_t *)GlobalLock(mem);
            *(BITMAPINFOHEADER *)p = {sizeof(BITMAPINFOHEADER), w, h, 1, 24, BI_RGB, (DWORD)(row * h)};
            for (int y = 0; y < h; y++) {  // upwards, without the fourth byte: every app reads that
                const uint8_t *in = (const uint8_t *)&g_pic.bgrx[(size_t)(h - 1 - y) * w];
                uint8_t *out = p + sizeof(BITMAPINFOHEADER) + (size_t)y * row;
                for (int x = 0; x < w; x++) memcpy(out + x * 3, in + x * 4, 3);
            }
            GlobalUnlock(mem);
        }
    }
    if (mem && OpenClipboard(g_main)) {
        EmptyClipboard();
        if (SetClipboardData(CF_DIB, mem)) mem = nullptr, said = L"The picture is copied: paste it wherever you like.";
        CloseClipboard();
    }
    if (mem) GlobalFree(mem);
    SetWindowTextW(g_status, said);
}

void stopPicking() {
    g_picking = false;
    SetWindowTextW(g_pick, L"Pick a white spot");
}

LRESULT CALLBACK viewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: ValidateRect(hwnd, nullptr), SetEvent(g_redraw); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        SetEvent(g_redraw);
        return 0;
    case WM_LBUTTONDBLCLK: toggleFull(); return 0;
    case WM_SETCURSOR:
        if (g_picking && LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursor(nullptr, IDC_CROSS)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: {
        if (!g_picking) return 0;
        int w, h, cut;
        { std::lock_guard<std::mutex> lk(g_pic.lock); w = g_pic.w, h = g_pic.h, cut = g_pic.cut; }
        RECT rc;
        GetClientRect(hwnd, &rc);
        D2D1_RECT_F r = pictureRect((float)rc.right, (float)rc.bottom, w, h);
        float x = (GET_X_LPARAM(lp) - r.left) / (r.right - r.left) * w, y = (GET_Y_LPARAM(lp) - r.top) / (r.bottom - r.top) * h;
        if (w && x >= 0 && y >= 0 && x < w && y < h) {
            g_pickX = (int)x + (w == Camera::kNarrow ? 32 : 0), g_pickY = (int)y + cut, g_pickRounds = 5;
            setStatus(L"Setting white balance...");
        }
        stopPicking();
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- Microphone: level slider and one meter per microphone (the PS3 Eye has four).
struct Mic {
    IMMDevice *dev = nullptr;
    IAudioEndpointVolume *vol = nullptr;
    IAudioClient *client = nullptr;
    IAudioCaptureClient *capture = nullptr;
    WAVEFORMATEX *fmt = nullptr;
    IAudioClient2 *raw = nullptr;  // the untouched sound, while the Sound tab shows it
    IAudioCaptureClient *rawCapture = nullptr;
    float peak[8] = {};
    int channels = 0;
    bool found = false;
    double late = 0, newest = 1e9;  // ms from the microphone to an app, measured; the lowest seen since the last time it was shown
    ULONGLONG measured = 0;
} g_mic;

// This camera's microphone, in one of these states (DEVICE_STATE_...). No camera: the first PS3 Eye's. To be released.
IMMDevice *micOf(const std::wstring &camera, DWORD states) {
    IMMDevice *mic = nullptr;
    IMMDeviceEnumerator *en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return nullptr;
    IMMDeviceCollection *all = nullptr;
    UINT n = 0;
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, states, &all))) all->GetCount(&n);
    // The endpoint's property {b3f8fa53-...},2 holds its USB device's instance path.
    const PROPERTYKEY kDevPath = {{0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}}, 2};
    // "6&1a2b3c4&1&0000" is the camera's part of the USB device, "6&1A2B3C4&1&0001" its microphones' part.
    std::wstring same = camera;
    for (auto &c : same) c = towupper(c);
    same = L"\\" + same.substr(0, same.rfind(L'&') + 1);
    for (UINT i = 0; i < n && !mic; i++) {
        IMMDevice *d = nullptr;
        IPropertyStore *ps = nullptr;
        if (FAILED(all->Item(i, &d))) continue;
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(kDevPath, &v)) && v.vt == VT_LPWSTR) {
            std::wstring p = v.pwszVal;
            for (auto &c : p) c = towupper(c);
            if (p.find(L"VID_1415&PID_2000") != std::wstring::npos && p.find(same) != std::wstring::npos) std::swap(mic, d);
        }
        PropVariantClear(&v);
        if (ps) ps->Release();
        if (d) d->Release();
    }
    if (all) all->Release();
    en->Release();
    return mic;
}

// The microphone of the shown camera. Never another camera's: that hid that this one's didn't work.
void openMic() {
    if (!(g_mic.dev = micOf(shownCamera(), DEVICE_STATE_ACTIVE))) return;
    g_mic.found = true;
    g_mic.dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&g_mic.vol);
    if (FAILED(g_mic.dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&g_mic.client))) return;
    if (FAILED(g_mic.client->GetMixFormat(&g_mic.fmt)) || g_mic.fmt->wBitsPerSample != 32) return;  // Windows mixes in 32-bit float
    if (FAILED(g_mic.client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, g_mic.fmt, nullptr)) ||
        FAILED(g_mic.client->GetService(IID_PPV_ARGS(&g_mic.capture))) || FAILED(g_mic.client->Start()))
        return;
    g_mic.channels = g_mic.fmt->nChannels < 8 ? g_mic.fmt->nChannels : 8;
}

constexpr bool kEffects = sizeof(void *) == 8;  // Windows runs 64-bit effects only, and the setup gives 64-bit Windows this app in 64 bits
// Our effect (micapo.cpp) is attached to this microphone.
bool micEffectOn(IMMDevice *mic = g_mic.dev) {
    LPWSTR id = nullptr;
    if (!mic || FAILED(mic->GetId(&id))) return false;
    std::wstring s = id;  // "{0.0.1.00000000}.{endpoint}"
    CoTaskMemFree(id);
    s = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Capture\\" + s.substr(s.rfind(L'{')) + L"\\FxProperties";
    wchar_t t[64];
    DWORD cb = sizeof t;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, s.c_str(), L"{D04E05A6-594B-4FB6-A80D-01AF5EED7D1D},6", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, t, &cb) &&
           !_wcsicmp(t, L"{6E2A4C64-7F3B-4E0B-9B52-3D0C2E5A9E01}");
}

SoundTest g_test;

// What the effect takes away can't be asked from Windows, so while the graph shows it runs the same clean-up on the untouched sound.
std::unique_ptr<MicClean> g_removed;

// Starts or stops listening to the untouched microphone. Without it the graph shows only what apps get.
void listenRaw(bool on) {
    if (on == (g_mic.raw != nullptr) || !g_mic.dev || !g_mic.capture) return;
    if (on) {
        AudioClientProperties raw = {sizeof raw};
        raw.Options = AUDCLNT_STREAMOPTIONS_RAW;
        if (FAILED(g_mic.dev->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, (void **)&g_mic.raw))) return;
        if (SUCCEEDED(g_mic.raw->SetClientProperties(&raw)) && SUCCEEDED(g_mic.raw->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, g_mic.fmt, nullptr)) &&
            SUCCEEDED(g_mic.raw->GetService(IID_PPV_ARGS(&g_mic.rawCapture))))
            g_mic.raw->Start();
        if (micEffectOn() && g_mic.fmt->nChannels <= MicClean::kMaxCh) {
            g_removed = std::make_unique<MicClean>();
            g_removed->reset(g_mic.fmt->nChannels, true), g_removed->set(loadSettings(g_shownIs)), g_removed->giveRemoved(true);
        }
        return;
    }
    g_removed.reset();
    g_mic.raw->Stop();
    if (g_mic.rawCapture) g_mic.rawCapture->Release(), g_mic.rawCapture = nullptr;
    g_mic.raw->Release(), g_mic.raw = nullptr;
}

// ---- What moves on the screen is drawn here, on a thread of its own, in step with the screen: the preview, or the sound on the Sound tab.
SoundGraph g_graph;
std::mutex g_graphLock;  // of g_graph: pollMic adds the sound, drawLoop draws it
std::atomic<bool> g_graphOn{false};

IDWriteTextFormat *graphFont(IDWriteFactory *write, float &row) {
    LOGFONTW f = {};
    GetObjectW((HFONT)SendMessageW(g_soundView, WM_GETFONT, 0, 0), sizeof f, &f);
    const float px = (float)abs(f.lfHeight);
    row = ceilf(px * 1.35f) + 4;
    IDWriteTextFormat *font = nullptr;
    write->CreateTextFormat(f.lfFaceName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"", &font);
    return font;
}

void drawLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);  // little work, but on time
    Card card;
    Canvas picture(card), sound(card);
    bool was = g_graphOn, freed = false;
    ID2D1Bitmap *bmp = nullptr;
    IDWriteFactory *write = nullptr;
    IDWriteTextFormat *font = nullptr;
    float row = 0;
    double last = 0;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory), (IUnknown **)&write);
    while (!g_quit) {
        const bool graph = g_graphOn;
        HWND hwnd = graph ? g_soundView : g_view;
        Canvas &c = graph ? sound : picture;
        // What isn't on screen gives its memory back: 20 to 60 MB, most of it the graphics card's. Making it again takes a few ms.
        if (const bool away = IsIconic(g_main); graph != was || (away && !freed)) {
            if (away || graph) { if (bmp) bmp->Release(), bmp = nullptr; picture.drop(); }
            if (away || !graph) g_graph.lost(), sound.drop();
            was = graph, freed = away, card.tidy();
        } else freed = away;
        if (!graph && WaitForSingleObject(g_redraw, 100) != WAIT_OBJECT_0) continue;
        if (!IsWindowVisible(hwnd) || IsIconic(g_main)) { Sleep(50); continue; }
        if (!c.ready(hwnd)) { Sleep(50), SetEvent(g_redraw); continue; }
        const double now = c.wait();
        if (graph && !font && (!write || !(font = graphFont(write, row)))) { Sleep(1000); continue; }
        c.to()->BeginDraw();
        if (graph) {
            std::lock_guard<std::mutex> lk(g_graphLock);
            g_graph.advance(now - last), last = now;
            g_graph.paint(c.to(), write, font, row);
        } else {
            std::lock_guard<std::mutex> lk(g_pic.lock);
            const UINT w = g_pic.w, h = g_pic.h;
            if (w && (!bmp || w != bmp->GetPixelSize().width || h != bmp->GetPixelSize().height)) {
                if (bmp) bmp->Release(), bmp = nullptr;
                c.to()->CreateBitmap(D2D1::SizeU(w, h), D2D1::BitmapProperties({DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}), &bmp);
            }
            c.to()->Clear(D2D1::ColorF(0.06f, 0.06f, 0.07f));
            if (bmp && w) {
                bmp->CopyFromMemory(nullptr, g_pic.bgrx.data(), w * 4);
                const D2D1_SIZE_F size = c.to()->GetSize();
                c.to()->DrawBitmap(bmp, pictureRect(size.width, size.height, w, h), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        c.show();
        if (!c.to()) {  // the graphics card was reset: everything on it is gone
            if (graph) g_graph.lost();
            else if (bmp) bmp->Release(), bmp = nullptr;
            SetEvent(g_redraw);
        }
    }
    if (bmp) bmp->Release();
    if (font) font->Release();
    if (write) write->Release();
    g_graph.lost();
}

// On the Sound tab the sound takes the picture's place.
void showSound() {
    const bool on = g_panel.tab() == Panel::kSoundTab;
    g_graphOn = on;
    if (on == (IsWindowVisible(g_soundView) != 0)) return;
    ShowWindow(g_soundView, on ? SW_SHOW : SW_HIDE);
    ShowWindow(g_view, on ? SW_HIDE : SW_SHOW);
}

void setText(HWND c, const wchar_t *t) {  // only when it changes, so it doesn't flicker
    wchar_t old[200];
    GetWindowTextW(c, old, 200);
    if (wcscmp(old, t)) SetWindowTextW(c, t);
}

// The sound test's buttons and text.
void showTest() {
    const auto s = g_test.state();
    const bool removed = SendMessageW(g_testRemoved, BM_GETCHECK, 0, 0) == BST_CHECKED;
    wchar_t t[200];
    if (s == SoundTest::kRecording) swprintf_s(t, L"Talk now, with a few pauses: %d s left.", g_test.secondsLeft());
    else if (s == SoundTest::kPlaying && removed) {
        const Settings c = loadSettings(g_shownIs);
        wcscpy_s(t, c.micClean && c.micNoise ? L"What goes should be noise. A faint voice in it is normal; if the words are clear, lower Strength." : L"Silence: Less noise is off, so nothing is taken away.");
    }
    else if (s == SoundTest::kPlaying) wcscpy_s(t, L"Playing until you stop it: try the settings. Clean-up off plays one microphone, untouched.");
    else if (const wchar_t *e = g_test.error()) wcscpy_s(t, e);
    else if (g_test.recorded()) wcscpy_s(t, L"The recording is forgotten when you close this app.");
    else wcscpy_s(t, L"Records 10 seconds, then plays them while you try the settings.");
    setText(g_testText, t);
    setText(g_testRec, s == SoundTest::kRecording ? L"Stop" : L"Record a test");
    setText(g_testPlay, s == SoundTest::kPlaying ? L"Stop" : L"Play");
    EnableWindow(g_testRec, g_mic.found);
    EnableWindow(g_testPlay, g_test.recorded());
}

void closeMic() {
    listenRaw(false);
    if (g_mic.client) g_mic.client->Stop();
    if (g_mic.capture) g_mic.capture->Release();
    if (g_mic.client) g_mic.client->Release();
    if (g_mic.vol) g_mic.vol->Release();
    if (g_mic.dev) g_mic.dev->Release();
    if (g_mic.fmt) CoTaskMemFree(g_mic.fmt);
    g_mic = Mic();
}

void showInfo();

// Reads what came in since the last call (shared-mode mix format: 32-bit float), for the meters, and on the Sound tab the graph.
void pollMic() {
    if (!g_mic.capture) return;
    const bool graph = IsWindowVisible(g_soundView) && g_mic.fmt->nSamplesPerSec == SoundGraph::kRate;
    listenRaw(graph);
    static SettingsWatch watch;
    if (WaitForSingleObject(watch.event(), 0) == WAIT_OBJECT_0) {
        watch.rearm();
        if (g_removed) g_removed->set(loadSettings(g_shownIs));
    }
    std::vector<float> first[SoundGraph::kLanes], all;  // microphone 1; all of them
    auto take = [&](std::vector<float> &to, const float *f, UINT32 n, DWORD flags) {
        for (UINT32 i = 0; graph && i < n; i++) to.push_back(flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : f[i * g_mic.fmt->nChannels]);
    };
    BYTE *data;
    UINT32 frames;
    DWORD flags;
    UINT64 at;  // when its first sample was recorded, in 100 ns
    while (g_mic.capture->GetBuffer(&data, &frames, &flags, nullptr, &at) == S_OK) {
        const float *f = (const float *)data;
        LARGE_INTEGER now, hz;
        QueryPerformanceCounter(&now), QueryPerformanceFrequency(&hz);
        // The lowest of many: this runs every 40 ms, so most have waited for it. An app that is told at once always gets that.
        if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) g_mic.newest = fmin(g_mic.newest, now.QuadPart * 1000.0 / hz.QuadPart - at / 1e4);
        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT))
            for (UINT32 i = 0; i < frames; i++)
                for (int c = 0; c < g_mic.channels; c++) {
                    float a = fabsf(f[i * g_mic.fmt->nChannels + c]);
                    if (a > g_mic.peak[c]) g_mic.peak[c] = a;
                }
        take(first[SoundGraph::kClean], f, frames, flags);
        g_mic.capture->ReleaseBuffer(frames);
    }
    while (g_mic.rawCapture && g_mic.rawCapture->GetBuffer(&data, &frames, &flags, nullptr, nullptr) == S_OK) {
        take(first[SoundGraph::kRaw], (const float *)data, frames, flags);
        if (g_removed) {
            all.assign((size_t)frames * g_mic.fmt->nChannels, 0.f);
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) memcpy(all.data(), data, all.size() * sizeof(float));
            g_removed->process(all.data(), all.data(), (int)frames);
            take(first[SoundGraph::kRemoved], all.data(), frames, 0);
        }
        g_mic.rawCapture->ReleaseBuffer(frames);
    }
    if (GetTickCount64() - g_mic.measured > 2000) {
        if (g_mic.measured && g_mic.newest > 0 && g_mic.newest < 500) g_mic.late = g_mic.newest;  // not the first, which waited for the window
        g_mic.measured = GetTickCount64(), g_mic.newest = 1e9;
        showInfo();  // also without a picture
    }
    if (!graph) return;
    if (g_test.state() == SoundTest::kPlaying) g_test.played(first[SoundGraph::kRaw], first[SoundGraph::kClean], first[SoundGraph::kRemoved]);  // what is heard now
    std::lock_guard<std::mutex> lk(g_graphLock);
    for (auto lane : {SoundGraph::kRaw, SoundGraph::kClean, SoundGraph::kRemoved}) g_graph.add(lane, first[lane]);
}

void paintMeters(HDC dc, RECT r) {
    FillRect(dc, &r, theme::backBrush());
    int n = g_mic.channels ? g_mic.channels : 1, gap = 3, bh = (r.bottom - r.top - gap * (n - 1)) / n;
    HBRUSH back = CreateSolidBrush(RGB(12, 12, 12)), lo = CreateSolidBrush(RGB(60, 190, 90)), hi = CreateSolidBrush(RGB(230, 80, 60));
    for (int c = 0; c < n; c++) {
        RECT b = {r.left, r.top + c * (bh + gap), r.right, r.top + c * (bh + gap) + bh};
        FillRect(dc, &b, back);
        float db = g_mic.peak[c] > 0 ? 20 * log10f(g_mic.peak[c]) : -60;  // -60..0 dB across
        int len = (int)((r.right - r.left) * (db < -60 ? 0 : (db + 60) / 60));
        RECT f = {b.left, b.top, b.left + len, b.bottom};
        FillRect(dc, &f, db > -3 ? hi : lo);
    }
    DeleteObject(back), DeleteObject(lo), DeleteObject(hi);
}

// ---- Main window: preview on top, a row of buttons with the live info, the status, then the tabbed settings panel.
INT_PTR CALLBACK panelProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {  // the app's own controls on the tabs
    case WM_HSCROLL:
        if ((HWND)lp == g_micVol) {
            if (g_mic.vol) g_mic.vol->SetMasterVolumeLevelScalar((float)SendMessageW(g_micVol, TBM_GETPOS, 0, 0) / 100, nullptr);
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_MIC_LESS || LOWORD(wp) == ID_MIC_MORE) {
            SendMessageW(g_micVol, TBM_SETPOS, TRUE, SendMessageW(g_micVol, TBM_GETPOS, 0, 0) + (LOWORD(wp) == ID_MIC_MORE ? 1 : -1));
            SendMessageW(dlg, WM_HSCROLL, TB_ENDTRACK, (LPARAM)g_micVol);
            return TRUE;
        }
        if (LOWORD(wp) == ID_NOISE && HIWORD(wp) == CBN_SELCHANGE) { g_show = (int)SendMessageW(g_noise, CB_GETCURSEL, 0, 0); return TRUE; }
        if (LOWORD(wp) == ID_SHARPENING) { g_sharpening = SendMessageW((HWND)lp, BM_GETCHECK, 0, 0) == BST_CHECKED; return TRUE; }
        if (LOWORD(wp) == ID_PICK) { SendMessageW(g_main, WM_COMMAND, wp, lp); return TRUE; }  // handled with the picture clicks
        if (LOWORD(wp) == ID_DARK) {
            if (!capturing().empty()) { g_darkStop = true; return TRUE; }  // Stop
            const std::wstring id = shownCamera();
            if (id.empty()) return TRUE;
            const uint32_t want = g_want;
            const DarkModes modes = chooseDark(dlg, cameraOn(id), cameraName(id), want & 0xFFFF, want >> 16);
            if (!modes.empty() && capturing().empty()) startDark(id, modes, kTakeDark), showDark();
            return TRUE;
        }
        if (LOWORD(wp) == ID_PIXELS && capturing().empty()) {
            const std::wstring id = shownCamera();
            if (id.empty()) return TRUE;
            const std::wstring title = L"Lay the lens of " + cameraName(id) + L" flat on a white phone screen";
            if (theme::ask(dlg, L"Capture flat frames", title.c_str(),
                           L"Flat frames are pictures of something evenly lit. They show how unevenly the pixels see dim light: grain that stays in the same place. It is taken away from then on.\n\n"
                           L"1. Show a white picture on the phone, full screen, at the lowest brightness. Turn off automatic brightness, and let the screen stay on for two minutes or more.\n"
                           L"2. Lay the lens on the middle of it and cover both with a cloth.\n\n"
                           L"It takes about a minute, once for each camera, and covers every mode. Take dark frames first, if you haven't.", L"&Start") && capturing().empty())
                startDark(id, {}, kTakePixels), showDark();
            return TRUE;
        }
        if (LOWORD(wp) == ID_MIC_FIX && !g_fixBusy) {
            const bool setUp = kEffects && g_mic.found && !g_micStuck;  // it works, only our clean-up isn't on it
            if (!theme::ask(g_main, kTitle, setUp ? L"Set up this microphone?" : L"Repair the microphone?", setUp ? L"This sets up the clean-up and the name of this microphone. All sound stops for a moment, and Windows will ask for administrator rights."
                                          : L"This switches the PS3 Eyes with a stuck microphone off and on, as unplugging them would, and sets up the clean-up if Windows didn't know one of them yet; all sound stops for a moment then. Close other apps that use them first. Windows will ask for administrator rights.",
                            setUp ? L"&Set up" : L"&Repair") || !capturing().empty()) return TRUE;
            if (g_fixThread.joinable()) g_fixThread.join();
            g_fixBusy = true, g_fixFailed = 0;
            { std::lock_guard<std::mutex> lk(g_camLock); g_darkId = g_camId; }  // the preview lets go of it
            g_test.stop();
            closeMic(), showMicVolume(), showTest(), showDark();
            g_fixThread = std::thread(fixLoop, setUp);
            return TRUE;
        }
        if (LOWORD(wp) == ID_RENAME) { renameShown(); return TRUE; }
        if (LOWORD(wp) == ID_SLEEP && !g_sleepBusy) {
            const bool on = SendMessageW(g_sleep, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (!theme::ask(g_main, kTitle, on ? L"Let the cameras sleep?" : L"Keep the cameras awake?", on ? L"Windows will ask for administrator rights. Afterwards, unplug all PS3 Eyes and plug them in again.\n\n"
                                         L"It also switches on \"USB selective suspend\" in the power plan in use, which lets other USB devices sleep too if they can. Unticking this puts everything back."
                                       : L"Windows will ask for administrator rights. Afterwards, unplug all PS3 Eyes and plug them in again.")) { showSleep(); return TRUE; }
            g_sleepBusy = true;
            g_sleepThread = std::thread(sleepLoop, on);
            showSleep(0);
            return TRUE;
        }
        if (LOWORD(wp) == ID_TEST_REC) {
            LPWSTR id = nullptr;
            if (g_test.state() == SoundTest::kRecording) g_test.finishRecording();
            else if (g_mic.dev && SUCCEEDED(g_mic.dev->GetId(&id))) g_test.record(id, g_shownIs, shownCamera()), CoTaskMemFree(id);
            showTest();
            return TRUE;
        }
        if (LOWORD(wp) == ID_TEST_PLAY) {
            if (g_test.state() == SoundTest::kPlaying) g_test.stop(); else g_test.play(g_shownIs);
            showTest();
            return TRUE;
        }
        if (LOWORD(wp) == ID_TEST_REMOVED) {
            g_test.giveRemoved(SendMessageW(g_testRemoved, BM_GETCHECK, 0, 0) == BST_CHECKED);
            showTest();
            return TRUE;
        }
        if (LOWORD(wp) >= ID_GRAPH_SHOW && LOWORD(wp) <= ID_GRAPH_LAST) {
            std::lock_guard<std::mutex> lk(g_graphLock);
            g_graph.shown[LOWORD(wp) - ID_GRAPH_SHOW] = SendMessageW((HWND)lp, BM_GETCHECK, 0, 0) == BST_CHECKED;
            return TRUE;
        }
        if (LOWORD(wp) == ID_MIC_SOUND) { ShellExecuteW(dlg, nullptr, L"control.exe", L"mmsys.cpl,,1", nullptr, SW_SHOWNORMAL); return TRUE; }
        break;
    case WM_NOTIFY: {
        auto *nm = (NMHDR *)lp;
        if (nm->idFrom == ID_ABOUT && (nm->code == NM_CLICK || nm->code == NM_RETURN)) {
            wchar_t folder[MAX_PATH] = L"";  // the guide is next to this app
            GetModuleFileNameW(nullptr, folder, MAX_PATH);
            if (wchar_t *end = wcsrchr(folder, L'\\')) *end = 0;
            ShellExecuteW(dlg, nullptr, ((NMLINK *)lp)->item.szUrl, nullptr, folder, SW_SHOWNORMAL);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM:
        if (wp == ID_METERS) { auto *di = (DRAWITEMSTRUCT *)lp; paintMeters(di->hDC, di->rcItem); return TRUE; }
        if (wp == ID_HIST) { 
            Scope sc;
            { std::lock_guard<std::mutex> lk(g_pic.lock); sc = g_pic.scope; }
            drawScope(((DRAWITEMSTRUCT *)lp)->hDC, ((DRAWITEMSTRUCT *)lp)->rcItem, sc, nullptr);
            return TRUE;
        }
        break;
    }
    g_panel.handle(dlg, msg, wp, lp, false);
    return msg == WM_INITDIALOG;
}

int dlu(int v) { RECT r = {0, 0, v, 0}; MapDialogRect(g_panelDlg, &r); return r.right; }

// How old picture and sound are when an app gets them. The picture's is estimated: half the exposure (a picture is on average half
// its exposure old) plus half a frame (the middle row's readout until the frame is complete) plus processing. The sound's is measured
// (pollMic) plus what the clean-up needs. The picture's size only when another app chose it: the preview's own is in the title bar.
void showInfo() {
    Camera::Live l;
    bool have;
    double stacked;
    int w, h, fps, strength;
    std::wstring src;
    {
        std::lock_guard<std::mutex> lk(g_pic.lock);
        stacked = g_pic.stacked, strength = g_pic.strength, l = g_pic.live, have = g_pic.haveLive, w = g_pic.w, h = g_pic.h, fps = g_pic.fps, src = g_pic.source;
    }
    if (have) g_panel.live(g_panelDlg, l, w == 320 ? 276 : 508, l.squeezed && w == 640 && fps == Camera::kSqueezedOnly);
    if (fps > 0) g_panel.strength(g_panelDlg, strength);
    const Settings s = loadSettings(g_shownIs);
    const double frameMs = 1000.0 / (std::max)(fps, 1), expMs = fmin(frameMs, l.exposure * frameMs / (w == 320 ? 278 : 510));  // a frame at most
    const double picture = fps > 0 && have && l.exposure > 0 ? expMs / 2 + frameMs / 2 + 0.2 : 0;
    const double sound = g_mic.late > 0 ? g_mic.late + (s.micClean && micEffectOn() ? MicClean::delayOf(s.micNoise, true) * 1000.0 / MicClean::kRate : 0) : 0;
    wchar_t t[400] = L"", old[160];
    int n = 0;
    auto say = [&](const wchar_t *f, auto... v) { n += swprintf_s(t + n, _countof(t) - n, f, v...); };
    if (fps > 0 && !src.empty()) say(L"%s: %s   ", src.c_str(), modeName(w, h, fps).c_str());
    if (picture || sound) say(L"Delay: ");
    if (picture) say(L"picture %.0f ms", picture);
    if (sound) say(picture ? L", sound %.0f ms" : L"sound %.0f ms", sound);
    if (picture && sound) say(L" (%.0f ms %s)", fabs(sound - picture), sound >= picture ? L"after the picture" : L"before the picture");
    if (fps > 0 && have && l.exposure > 0) say(L"   Exposure %.1f ms", expMs);
    if (fps > 0 && stacked > 0) say(L"   Noise filter: %.0f frames", stacked);
    setText(g_info, t);
    g_inputScope = g_panel.tab() <= Panel::kWhiteTab;  // the camera's own settings are for that one
    g_histogram = (g_inputScope || g_panel.tab() == Panel::kPictureTab) && !g_full;
    if (g_histogram && fps > 0) {
        Scope sc;
        double blown;
        int black, white;
        { std::lock_guard<std::mutex> lk(g_pic.lock); sc = g_pic.scope, blown = g_pic.blown, black = g_pic.black, white = g_pic.white; }
        g_panel.levels(g_panelDlg, black, white), g_panel.scope(g_panelDlg, sc);
        wchar_t ht[160];
        swprintf_s(ht, L"What the camera gives, before the Picture tab: darkest %d, brightest %d (255 is white). Too bright for the camera itself: %.1f %%.", sc.lo, sc.hi, 100 * blown);
        for (int i = 0; i < 2; i++) {
            GetWindowTextW(g_histText[i], old, 160);
            if (wcscmp(old, ht)) SetWindowTextW(g_histText[i], ht);
            InvalidateRect(g_hist[i], nullptr, FALSE);
        }
    }
}

// The settings on the right; the preview beside them, as big as fits, and under it the live info and the status. The cameras' tabs and
// after them the preview's controls are in the title bar, or in high contrast, where Windows' own bar stays, in a row under the preview.
void layout() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int show = g_full ? SW_HIDE : SW_SHOW;
    for (HWND c = GetWindow(g_main, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (c != g_view && c != g_soundView) ShowWindow(c, c == g_camera && !TabCtrl_GetItemCount(c) ? SW_HIDE : show);
    showSound();
    // Without the old pixels: by the time a control moves, its neighbours may have drawn over them.
    auto place = [](HWND w, int x, int y, int cx, int cy) { SetWindowPos(w, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS); };
    if (g_full) { place(g_view, 0, 0, rc.right, rc.bottom), place(g_soundView, 0, 0, rc.right, rc.bottom); return; }
    RECT pr;
    GetWindowRect(g_panelDlg, &pr);
    const int pw = pr.right - pr.left, ph = pr.bottom - pr.top, m = dlu(6), row = dlu(14), w = rc.right - pw - 2 * m;
    const int bar = theme::barHeight(g_main), top = bar ? bar : m, rows = bar ? 2 : 3, h = std::min((int)rc.bottom - top - 3 * m - rows * row, w * 3 / 4), left = m;
    place(g_view, left, top, w, h);
    place(g_soundView, left, top, w, h);
    HWND on = GetDlgItem(g_main, ID_PREVIEW_ON), full = GetDlgItem(g_main, ID_FULL), copy = GetDlgItem(g_main, ID_COPY);
    RECT mr, tr = {};
    GetWindowRect(g_mode, &mr);
    const int mh = mr.bottom - mr.top;  // a menu's height is its font's
    const int tabs = TabCtrl_GetItemCount(g_camera);
    if (tabs) TabCtrl_GetItemRect(g_camera, 0, &tr);
    const int all = tabs * (tr.right - tr.left) + dlu(4);  // all are as wide. With less room Windows adds arrows to scroll them
    int y = top + h + m;
    if (bar) {
        const RECT free = theme::placeBar(g_main);
        const int modeW = dlu(80), onW = dlu(40), icon = theme::barButtonWidth(g_main), more = m + onW + m + modeW + m + 2 * icon;
        const int tabsW = std::max(std::min(all, (int)(free.right - free.left) - more), 0);
        place(g_camera, free.left, (bar - tr.top - tr.bottom) / 2, tabsW, tr.top + tr.bottom);
        int x = free.left + tabsW + m;
        place(on, x, (bar - row) / 2, onW, row), x += onW + m;
        place(g_mode, x, (bar - mh) / 2, modeW, dlu(200)), x += modeW + m;
        for (HWND c : {full, copy}) theme::placeButton(c, x), x += icon;
    } else {
        int x = left;
        auto next = [&](HWND c, int dy, int cx, int cy) { place(c, x, y + dy, cx, cy), x += cx + m; };
        next(on, 0, dlu(42), row), next(g_mode, (row - mh) / 2, dlu(80), dlu(200)), next(full, 0, dlu(60), row), next(copy, 0, dlu(100), row);
        next(g_camera, 0, std::min(all, std::max((int)rc.right - m - x, 0)), row);
        y += row;
    }
    place(g_info, left, y, w, row);
    place(g_status, left, y + row, w, row);
    place(g_panelDlg, rc.right - pw, top - dlu(2), pw, ph);
    RedrawWindow(g_main, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void showMicVolume() {
    float v = 0;
    if (g_mic.vol && SUCCEEDED(g_mic.vol->GetMasterVolumeLevelScalar(&v))) SendMessageW(g_micVol, TBM_SETPOS, TRUE, lroundf(v * 100));
    for (HWND c : {g_micVol, g_micLess, g_micMore}) EnableWindow(c, g_mic.vol != nullptr);
    SetWindowTextW(g_micLabel, g_mic.found ? L"Microphone level" : L"Microphone not found");
    EnableWindow(g_micFix, (!g_mic.found || g_micStuck || (kEffects && !micEffectOn())) && !g_fixBusy && capturing().empty());
    SetWindowTextW(g_micEffect, g_fixBusy ? L"Repairing the microphone. Windows asks for administrator rights; then it takes up to half a minute."
                                : g_fixFailed == 2 ? L"Not repaired: it needs administrator rights."
                                : g_fixFailed ? L"That didn't help. Close other apps that use the camera and try again, or unplug the camera and plug it in again."
                                : g_micStuck ? L"This microphone is stuck and gives no sound. Click Fix the microphone."
                                : !g_mic.found ? L"Windows has no working microphone for this camera. Click Fix the microphone." : micEffectOn() ? L"The clean-up works on this microphone, for all apps."
                                : kEffects ? L"Not set up on this microphone yet, as happens in a new USB port. Click Fix the microphone." : L"The clean-up needs 64-bit Windows.");
}

std::vector<std::wstring> g_ports;  // where the cameras of g_names are plugged in
std::vector<std::wstring> g_trouble;  // and what is wrong with them, if anything

// A warning sign on the tab of every camera with a problem, and on the settings page that says what to do about the shown one's.
void showTrouble() {
    const std::wstring shown = shownCamera();
    std::vector<std::pair<std::wstring, std::wstring>> names;
    { std::lock_guard<std::mutex> lk(g_camLock); names = g_names; }
    bool sound = false;
    g_trouble.assign(names.size(), L"");
    for (size_t i = 0; i < names.size(); i++) {
        const bool here = names[i].first == shown;
        // One that is switched off in Windows is fine: that was somebody's choice.
        IMMDevice *mic = micOf(names[i].first, DEVICE_STATE_ACTIVE | DEVICE_STATE_DISABLED);
        std::wstring &t = g_trouble[i];
        if (g_fixBusy) t = L"";
        else if (!mic) t = L"its microphone doesn't work. See the Sound tab";
        else if (here && g_micStuck) t = L"its microphone is stuck and gives no sound. See the Sound tab";
        else if (kEffects && !micEffectOn(mic)) t = L"the sound clean-up isn't set up on its microphone. See the Sound tab";
        if (mic) mic->Release();
        if (here) sound = !t.empty();
        if (here && g_noPicture) t = L"it sends no picture. Unplug it and plug it in again";
        if ((int)i < TabCtrl_GetItemCount(g_camera)) theme::warn(g_camera, (int)i, !t.empty());
    }
    g_panel.warn(Panel::kSoundTab, sound);
}

// A microphone comes a moment after its camera, and can go by itself.
void watchMic() {
    IMMDevice *mic = micOf(shownCamera(), DEVICE_STATE_ACTIVE);
    if ((mic != nullptr) != g_mic.found && !g_fixBusy) closeMic(), openMic(), showMicVolume(), showTest();
    if (mic) mic->Release();
    showTrouble();
}

void showCamera(const std::wstring &id) {
    if (g_darkLast == shownCamera()) g_darkLast.clear();  // seen
    { std::lock_guard<std::mutex> lk(g_camLock); g_camId = id; }
    g_shownIs = cameraOn(id);
    g_panel.setCamera(g_panelDlg, g_shownIs);
    g_test.stop();
    biasIfNone();
    closeMic(), openMic(), showMicVolume(), showTest(), showDark();
}

// Makes a tab for each camera when cameras come or go. look: first find out which is which,
// if that isn't sure; this is called again then.
void listCameras(bool look) {
    static std::vector<std::wstring> before;
    std::vector<std::wstring> ports, all = listDevices(&ports), is;
    bool allSure = true;
    for (const auto &p : all) {
        bool sure;
        is.push_back(cameraOn(cameraId(p), &sure));
        allSure &= sure;
    }
    if (look && !allSure) {
        if (g_whoBusy) { SetTimer(g_main, TIMER_CAMERAS, 1000, nullptr); return; }
        if (g_whoThread.joinable()) g_whoThread.join();
        g_whoBusy = true;
        g_whoThread = std::thread(whoLoop);
        return;
    }
    std::vector<size_t> order(all.size());  // by number
    std::vector<int> number;
    for (size_t i = 0; i < order.size(); i++) order[i] = i, number.push_back(cameraNumber(is[i]));
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return number[a] < number[b]; });
    for (auto *v : {&all, &ports, &is}) {
        const auto old = *v;
        for (size_t i = 0; i < order.size(); i++) (*v)[i] = old[order[i]];
    }
    std::vector<std::wstring> now = all;
    now.insert(now.end(), is.begin(), is.end());
    for (const auto &c : is) now.push_back(givenName(c));
    if (allSure) for (const auto &c : is) listCamera(c);
    EnableWindow(g_rename, allSure && !all.empty());
    if (now == before && !shownCamera().empty()) return;
    before = now;
    showSleep();
    {
        std::lock_guard<std::mutex> lk(g_camLock);
        g_names.clear();
        for (size_t i = 0; i < all.size(); i++) {
            const std::wstring given = givenName(is[i]);
            g_names.push_back({cameraId(all[i]), given.empty() ? L"Camera " + std::to_wstring(cameraNumber(is[i])) : given});
        }
    }
    const std::wstring was = shownCamera(), wish = was.empty() ? chosenCamera() : g_shownIs;
    int at = 0;
    TabCtrl_DeleteAllItems(g_camera);
    g_ports = ports;
    for (size_t i = 0; i < all.size(); i++) {
        std::wstring t = cameraName(cameraId(all[i]));
        TCITEMW it = {TCIF_TEXT};
        it.pszText = &t[0];
        TabCtrl_InsertItem(g_camera, (int)i, &it);
        if (is[i] == wish) at = (int)i;
    }
    TabCtrl_SetCurSel(g_camera, at);
    layout();
    if (!all.empty() && (cameraId(all[at]) != was || is[at] != g_shownIs)) showCamera(cameraId(all[at]));
    else if (!all.empty()) biasIfNone(), showDark();
}

// ---- Renaming the shown camera: for DirectShow programs at once; Windows' own lists need administrator rights (names.h).
INT_PTR CALLBACK nameProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    static std::wstring *name;
    if (msg == WM_INITDIALOG) {
        name = (std::wstring *)lp;
        theme::window(dlg), theme::frame(dlg);
        for (int id : {IDOK, IDCANCEL}) theme::control(GetDlgItem(dlg, id));
        SendDlgItemMessageW(dlg, ID_NAME_TEXT, EM_LIMITTEXT, 40, 0);
        SetDlgItemTextW(dlg, ID_NAME_TEXT, name->c_str());
        return TRUE;
    }
    if (msg != WM_COMMAND || (LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL)) return FALSE;
    wchar_t t[64] = L"";
    GetDlgItemTextW(dlg, ID_NAME_TEXT, t, _countof(t));
    if (LOWORD(wp) == IDOK) *name = tidyName(t);
    EndDialog(dlg, LOWORD(wp));
    return TRUE;
}

void renameShown() {
    bool sure;
    const std::wstring camera = cameraOn(shownCamera(), &sure);
    if (!sure || !IsWindowEnabled(g_main)) return;
    std::wstring name = givenName(camera);
    if (DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_NAME), g_main, nameProc, (LPARAM)&name) != IDOK) return;
    renameCamera(camera, name);
    listCameras(false);
    if (windowsNames(false)) return setStatus(L"Renamed. Programs that are open may need a restart to show it.", true);
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SHELLEXECUTEINFOW x = {sizeof x, SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI, g_main, L"runas", exe, L"/names", nullptr, SW_HIDE};
    const bool started = ShellExecuteExW(&x) && x.hProcess;
    DWORD code = 1;
    if (started) WaitForSingleObject(x.hProcess, 15000), GetExitCodeProcess(x.hProcess, &code), CloseHandle(x.hProcess);
    setStatus(!code ? L"Renamed. Programs that are open may need a restart to show it."
              : started ? L"Renamed for DirectShow programs. Windows did not take the name for its own lists."
                        : L"Renamed for DirectShow programs. Windows' own camera and microphone names stay without administrator rights.", true);
}

LRESULT CALLBACK mainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT done;
    if (theme::barMessage(hwnd, msg, wp, lp, done)) return done;
    switch (msg) {
    case WM_CREATE: {
        g_main = hwnd;
        theme::window(hwnd), theme::frame(hwnd), theme::bar(hwnd);
        g_panelDlg = CreateDialogParamW(g_inst, MAKEINTRESOURCEW(IDD_APP_PANEL), hwnd, panelProc, 0);
        HFONT font = (HFONT)SendMessageW(g_panelDlg, WM_GETFONT, 0, 0);
        auto make = [&](const wchar_t *cls, const wchar_t *text, DWORD style, int id) {
            HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)id, g_inst, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)font, FALSE);
            theme::control(c);
            return c;
        };
        g_view = CreateWindowExW(0, L"PS3EyeView", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd, nullptr, g_inst, nullptr);
        HWND on = make(L"BUTTON", L"Preview", BS_AUTOCHECKBOX | WS_TABSTOP, ID_PREVIEW_ON);
        SendMessageW(on, BM_SETCHECK, BST_CHECKED, 0);
        HWND full = make(L"BUTTON", L"Full screen", BS_PUSHBUTTON | WS_TABSTOP, ID_FULL);
        HWND copy = make(L"BUTTON", L"Copy the picture (Ctrl+C)", BS_PUSHBUTTON | WS_TABSTOP, ID_COPY);
        if (theme::on()) theme::barButton(full, 'f'), theme::barButton(copy, 'c');
        g_soundView = make(L"STATIC", L"", SS_OWNERDRAW | SS_NOTIFY, ID_SOUND_GRAPH);
        ShowWindow(g_soundView, SW_HIDE);
        g_status = make(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, ID_STATUS);
        g_info = make(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, ID_INFO);
        g_pick = g_panel.add(g_panelDlg, Panel::kWhiteTab, L"BUTTON", L"Pick a white spot", BS_PUSHBUTTON | WS_TABSTOP,
                             60, Panel::kWbBottom, 100, 14, ID_PICK);  // with the white balance controls
        g_mode = make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_MODE);  // the preview's own mode
        for (SIZE z : {SIZE{640, 480}, SIZE{640, 400}, SIZE{640, 360}, SIZE{Camera::kNarrow, 432}, SIZE{Camera::kNarrow, 324}, SIZE{320, 240}})
            for (int f : Camera::rates(z.cx)) {
                const int cut = z.cx == 320 ? 0 : (480 - z.cy) / 2;
                if (cut && (f < 30 || f == 33 || f == 40 || f == 135)) continue;  // not in the driver's list either
                int i = (int)SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)modeName(z.cx, z.cy, f).c_str());
                SendMessageW(g_mode, CB_SETITEMDATA, i, MAKELPARAM(z.cx | cut / 2 << 10, f));
                if (z.cy == 480 && f == 60) SendMessageW(g_mode, CB_SETCURSEL, i, 0);
            }
        g_camera = make(WC_TABCONTROLW, L"", TCS_FIXEDWIDTH | TCS_TOOLTIPS | TCS_FOCUSNEVER | WS_CLIPCHILDREN | WS_TABSTOP, ID_CAMERA);
        TabCtrl_SetItemSize(g_camera, dlu(58), dlu(15));
        theme::barTabs(g_camera, dlu(58)), theme::tipLook(TabCtrl_GetToolTips(g_camera));
        g_dark = g_panel.add(g_panelDlg, Panel::kProcessingTab, L"BUTTON", L"Capture dark frames...", BS_PUSHBUTTON | WS_TABSTOP,
                             7, Panel::kDarkBottom, 90, 14, ID_DARK);
        g_pixels = g_panel.add(g_panelDlg, Panel::kProcessingTab, L"BUTTON", L"Capture flat frames...", BS_PUSHBUTTON | WS_TABSTOP,
                               7, Panel::kDarkBottom + 18, 90, 14, ID_PIXELS);
        g_darkText = g_panel.add(g_panelDlg, Panel::kProcessingTab, L"STATIC", L"", SS_LEFT, 101, Panel::kDarkBottom - 1, 138, 34, ID_DARK_TEXT);
        g_panel.add(g_panelDlg, Panel::kProcessingTab, L"STATIC", L"Show", SS_LEFT, 7, Panel::kDarkBottom + 41, 40, 10, 0);
        g_noise = g_panel.add(g_panelDlg, Panel::kProcessingTab, WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 60, Panel::kDarkBottom + 39, 172, 120, ID_NOISE);
        for (const wchar_t *t : {L"The picture", L"The saved dark frames", L"The saved flat frames", L"How much each pixel changes, live", L"Bias frames, live (electronic noise)", L"Dark minus bias frames (sensor noise)",
                                 L"How much each pixel varies in bias frames", L"One bias frame less their mean"}) SendMessageW(g_noise, CB_ADDSTRING, 0, (LPARAM)t);
        SendMessageW(g_noise, CB_SETCURSEL, 0, 0);
        theme::tip(g_dark, L"Do this once for each camera. Cover the lens completely, for example with a cap of foil under a cloth. The camera then measures its own stripes and specks, which are taken out of every picture from then on. Half a minute for one mode, eight minutes for all.");
        theme::tip(g_pixels, L"Do this once for each camera, after the dark frames. Lay the lens flat on a phone that shows a white picture at its lowest brightness, and cover both with a cloth. About half of the grain that stays in place in dim light is gone from then on. It takes about a minute.");
        theme::tip(g_noise, L"For the curious: the camera's own noise as a picture. Leave it on The picture. It changes only this window, not other apps.");
        theme::tip(g_panel.add(g_panelDlg, Panel::kPictureTab, L"BUTTON", L"Show sharpening", BS_AUTOCHECKBOX | WS_TABSTOP, 158, Panel::kStackedHeight - 21, 80, 12, ID_SHARPENING),
                   L"Only what LumaSharpen adds, to find its best Strength and Limit: grey is no change, brighter and darker is what is added and taken away, 4 times as strong as in the picture. Only in this window.");
        showDark();
        for (int i : {0, 1}) {  // the histogram beside the settings that it is for; the Picture tab has it behind the curve
            const int tab = i ? Panel::kWhiteTab : Panel::kCameraTab, tall = i ? 90 : 68;
            g_hist[i] = g_panel.add(g_panelDlg, tab, L"STATIC", L"", SS_OWNERDRAW, g_panel.second(tab).x + 7, g_panel.second(tab).y + 2, 225, tall, ID_HIST);
            g_histText[i] = g_panel.add(g_panelDlg, tab, L"STATIC", L"", SS_LEFT, g_panel.second(tab).x + 7, g_panel.second(tab).y + tall + 6, 225, 20, ID_HIST_TEXT);
        }
        const POINT cam = g_panel.second(Panel::kCameraTab);
        g_sleep = g_panel.add(g_panelDlg, Panel::kCameraTab, L"BUTTON", L"Let the cameras sleep while no app uses them", BS_AUTOCHECKBOX | WS_TABSTOP, cam.x + 7, cam.y + 95, 225, 12, ID_SLEEP);
        g_sleepText = g_panel.add(g_panelDlg, Panel::kCameraTab, L"STATIC", L"", SS_LEFT, cam.x + 18, cam.y + 108, 214, 20, ID_SLEEP_TEXT);
        theme::tip(g_sleep, L"Saves some power. The camera falls asleep after some seconds and wakes when an app opens it. Windows asks for administrator rights; then unplug the cameras and plug them in again.");
        g_rename = g_panel.add(g_panelDlg, Panel::kCameraTab, L"BUTTON", L"Rename this camera...", BS_PUSHBUTTON | WS_TABSTOP, 71, Panel::kStackedHeight - 22, 90, 14, ID_RENAME);  // beside Defaults
        EnableWindow(g_rename, FALSE);
        // Sound tab: under the clean-up controls whether it works here; then a meter per channel, and the level.
        const int sound = Panel::kSoundTab, top = g_panel.second(sound).y, col = g_panel.second(sound).x;
        g_micEffect = g_panel.add(g_panelDlg, sound, L"STATIC", L"", SS_LEFT, 7, Panel::kSoundBottom, 230, 20, ID_MIC_EFFECT);
        g_panel.add(g_panelDlg, sound, L"STATIC", L"What apps get, channels 1\u20134", SS_LEFT, col + 7, top + 2, 225, 10, 0);
        g_meters = g_panel.add(g_panelDlg, sound, L"STATIC", L"", SS_OWNERDRAW, col + 7, top + 14, 225, 34, ID_METERS);
        g_micLabel = g_panel.add(g_panelDlg, sound, L"STATIC", L"", SS_LEFT, col + 7, top + 55, 140, 10, ID_MIC_LABEL);
        g_micVol = g_panel.add(g_panelDlg, sound, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, col + 17, top + 67, 120, 12, ID_MIC_VOL);
        g_micLess = g_panel.add(g_panelDlg, sound, L"BUTTON", L"\u2212", BS_PUSHBUTTON, col + 7, top + 67, 10, 11, ID_MIC_LESS);
        g_micMore = g_panel.add(g_panelDlg, sound, L"BUTTON", L"+", BS_PUSHBUTTON, col + 137, top + 67, 10, 11, ID_MIC_MORE);
        SendMessageW(g_micVol, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        g_panel.add(g_panelDlg, sound, L"BUTTON", L"Sound settings...", BS_PUSHBUTTON | WS_TABSTOP, col + 156, top + 66, 76, 14, ID_MIC_SOUND);
        g_micFix = g_panel.add(g_panelDlg, sound, L"BUTTON", L"Fix the microphone", BS_PUSHBUTTON | WS_TABSTOP, col + 156, top + 50, 76, 14, ID_MIC_FIX);
        g_testRec = g_panel.add(g_panelDlg, sound, L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, col + 7, top + 87, 60, 14, ID_TEST_REC);
        g_testPlay = g_panel.add(g_panelDlg, sound, L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, col + 71, top + 87, 36, 14, ID_TEST_PLAY);
        g_testRemoved = g_panel.add(g_panelDlg, sound, L"BUTTON", L"Play what is removed", BS_AUTOCHECKBOX | WS_TABSTOP, col + 7, top + 104, 104, 12, ID_TEST_REMOVED);
        g_testText = g_panel.add(g_panelDlg, sound, L"STATIC", L"", SS_LEFT, col + 113, top + 84, 122, 30, ID_TEST_TEXT);
        g_panel.add(g_panelDlg, sound, L"STATIC", L"Show", SS_LEFT, col + 7, top + 126, 22, 10, 0);
        // shortcut: all three again at every start; save it in the registry when someone minds.
        const struct { const wchar_t *name; int x, w; } shows[] = {{L"Untouched", 30, 54}, {L"What apps get", 86, 68}, {L"Removed noise", 156, 76}};
        for (int i = 0; i < SoundGraph::kLanes; i++)
            SendMessageW(g_panel.add(g_panelDlg, sound, L"BUTTON", shows[i].name, BS_AUTOCHECKBOX | WS_TABSTOP, col + shows[i].x, top + 124, shows[i].w, 12, ID_GRAPH_SHOW + i), BM_SETCHECK, BST_CHECKED, 0);
        int aboutTab = g_panel.addTab(L"About");
        g_panel.add(g_panelDlg, aboutTab, L"SysLink",
                    L"PS3 Eye Camera " APP_VERSION_TEXT L" by CeeJay.dk (<a href=\"https://ceejay.dk\">ceejay.dk</a>)\n<a href=\"https://github.com/CeeJayDK/PS3Eye-for-Windows/releases\">New versions</a> and <a href=\"https://github.com/CeeJayDK/PS3Eye-for-Windows\">source code</a> are on GitHub."
                    L"\nFound a bug, or have an idea? <a href=\"https://github.com/CeeJayDK/PS3Eye-for-Windows/issues\">Tell me about it on GitHub</a>."
                    L"\n\nTHE BEST PICTURE AND SOUND\nRest the mouse on any setting to read what it does."
                    L"\n\nCamera: turn on Automatic exposure and gain, Keep detail in the brightest parts and Two exposures in turn. Set Light flicker to Automatic and leave the two options under it on."
                    L"\n\nWhite balance: Automatic."
                    L"\n\nProcessing: do these two once for each camera. They clearly make the picture better, most of all in dim light:"
                    L"\n1. Capture dark frames, with the lens covered. This takes away the camera's own stripes and specks."
                    L"\n2. Capture flat frames, with the lens on a phone that shows white. This takes away much of the grain that stays in place."
                    L"\nThen turn on the Noise filter, with Automatic. It averages the last pictures where nothing moves, so grain goes and moving things stay sharp."
                    L"\n\nPicture: turn on Automatic levels."
                    L"\n\nSound: it is good as it comes. Keep Clean up the sound on, and Voice filter too, except for music."
                    L"\n\n<a href=\"Guide.txt\">Open the whole guide</a>",
                    0, 7, Panel::kTop + 4, 230, Panel::kStackedHeight - Panel::kTop - 12, ID_ABOUT);
        openMic();
        showMicVolume();
        showTest();
        listCameras(true);
        SetTimer(hwnd, TIMER_MIC, 40, nullptr);
        // As high as the settings, and wide enough for the whole height of a 4:3 preview.
        RECT pr, wa;
        GetWindowRect(g_panelDlg, &pr);
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int m = dlu(6), bar = theme::barHeight(hwnd), h = pr.bottom - pr.top + (bar ? bar : m);
        RECT wr, cr;
        GetWindowRect(hwnd, &wr), GetClientRect(hwnd, &cr);  // the frame takes what is between them
        wr.right += (h - (bar ? bar : m) - 3 * m - (bar ? 2 : 3) * dlu(14)) * 4 / 3 + 2 * m + pr.right - pr.left - cr.right, wr.bottom += h - cr.bottom;
        SetWindowPos(hwnd, nullptr, wa.left + 40, wa.top + 20, wr.right - wr.left, wr.bottom - wr.top, SWP_NOZORDER);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        if (!g_panelDlg) break;  // comes before WM_CREATE
        auto *mm = (MINMAXINFO *)lp;
        RECT r;  // room for the settings, and the row under the preview
        GetWindowRect(g_panelDlg, &r);
        r = {0, 0, r.right - r.left + dlu(312), r.bottom - r.top + dlu(6)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(hwnd));
        mm->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
        return 0;
    }
    case WM_DEVICECHANGE: SetTimer(hwnd, TIMER_CAMERAS, 1000, nullptr); return TRUE;  // Windows sends several; the camera takes a moment
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        SetTimer(hwnd, TIMER_SCALE, 500, nullptr);
        return 0;
    }
    case WM_APP_DARK:
        if (wp == (WPARAM)-1) g_darkResult = (int)lp, g_darkLast = g_darkRunId, biasIfNone(), showMicVolume();  // for a camera picked meanwhile; its button
        else g_darkAt = {(int)(wp & 0xFF), LOWORD(lp), HIWORD(lp), (int)(wp >> 8 & 0xFF), (int)(wp >> 16 & 0xFF)};
        showDark();
        return 0;
    case WM_APP_MIC:  // lParam 1: the repair is over, wParam as runAsAdmin; 0: the preview looked whether the sound is stuck
        if (lp) {
            if (g_fixThread.joinable()) g_fixThread.join();
            g_fixFailed = (int)wp;
            closeMic(), openMic(), showTest(), showDark(), biasIfNone();
        } else if (!g_micStuck) g_fixFailed = 0;
        showMicVolume();
        return 0;
    case WM_APP_WHO: listCameras(false); return 0;
    case WM_APP_SLEEP:
        if (g_sleepThread.joinable()) g_sleepThread.join();
        showSleep(wp ? (int)wp : 3);
        return 0;
    case WM_APP_FRAME:
        if (wp) { std::lock_guard<std::mutex> lk(g_pic.lock); SetWindowTextW(g_status, g_pic.status.c_str()); }
        else {
            SetEvent(g_redraw);
            static ULONGLONG next;  // the live values, 4 times a second
            if (GetTickCount64() >= next) next = GetTickCount64() + 250, showInfo();
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_CAMERAS) KillTimer(hwnd, TIMER_CAMERAS), listCameras(true);
        // Another display scaling: everything in the window has its size from the start, so the app starts again, once nothing goes on in it.
        if (wp == TIMER_SCALE && GetAsyncKeyState(VK_LBUTTON) >= 0 && !g_full && IsWindowEnabled(hwnd) && capturing().empty() && !g_fixBusy && !g_sleepBusy && g_test.state() == SoundTest::kIdle)
            KillTimer(hwnd, TIMER_SCALE), g_again = GetDpiForWindow(hwnd) != g_dpi, g_again && (GetWindowRect(hwnd, &g_spot), g_max = IsZoomed(hwnd), g_tab = g_panel.tab(), DestroyWindow(hwnd));
        if (wp == TIMER_MIC && (!g_full || g_graphOn)) {
            showSound();
            for (int c = 0; c < g_mic.channels; c++) g_mic.peak[c] *= 0.85f;  // meters fall back slowly
            pollMic();
            static ULONGLONG look;
            if (GetTickCount64() >= look) look = GetTickCount64() + 2000, watchMic();
            if (g_panel.tab() == Panel::kSoundTab) InvalidateRect(g_meters, nullptr, FALSE), showTest();
            else if (g_test.state() != SoundTest::kIdle) g_test.stop();  // its Stop button is out of sight
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PREVIEW_ON: g_previewOn = IsDlgButtonChecked(hwnd, ID_PREVIEW_ON) == BST_CHECKED; break;
        case ID_PICK:
            g_picking = !g_picking;
            SetWindowTextW(g_pick, g_picking ? L"Click the picture..." : L"Pick a white spot");
            if (g_picking) SetWindowTextW(g_status, L"Click something white or light grey in the picture");
            break;
        case ID_FULL: toggleFull(); break;
        case ID_COPY: copyPicture(); break;
        case ID_SOUND_GRAPH: if (HIWORD(wp) == STN_DBLCLK) toggleFull(); break;
        case ID_MODE:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                LPARAM d = SendMessageW(g_mode, CB_GETITEMDATA, SendMessageW(g_mode, CB_GETCURSEL, 0, 0), 0);
                g_cut = (LOWORD(d) >> 10) * 2, g_want = (uint32_t)(LOWORD(d) & 1023) | (uint32_t)HIWORD(d) << 16;
            }
            break;
        }
        return 0;
    case WM_NOTIFY: {
        const auto *n = (NMHDR *)lp;
        if (n->hwndFrom == g_camera && n->code == TCN_SELCHANGE) {
            const size_t i = (size_t)TabCtrl_GetCurSel(g_camera);
            std::wstring id;
            { std::lock_guard<std::mutex> lk(g_camLock); if (i < g_names.size()) id = g_names[i].first; }
            if (!id.empty() && id != shownCamera()) showCamera(id), chooseCamera(g_shownIs);
        } else if (n->hwndFrom == g_camera && n->code == NM_RCLICK) {  // the camera under the mouse, then its name
            TCHITTESTINFO at = {};
            GetCursorPos(&at.pt), ScreenToClient(g_camera, &at.pt);
            const int i = TabCtrl_HitTest(g_camera, &at);
            if (i >= 0) TabCtrl_SetCurFocus(g_camera, i), renameShown();
        } else if (n->code == TTN_GETDISPINFOW && n->hwndFrom == TabCtrl_GetToolTips(g_camera) && n->idFrom < g_ports.size()) {
            static wchar_t tip[400];
            std::wstring name;
            { std::lock_guard<std::mutex> lk(g_camLock); if (n->idFrom < g_names.size()) name = g_names[n->idFrom].second; }
            const std::wstring &port = g_ports[n->idFrom];
            const std::wstring bad = n->idFrom < g_trouble.size() && !g_trouble[n->idFrom].empty() ? name + L": " + g_trouble[n->idFrom] + L".\n" : L"";
            swprintf_s(tip, L"%s%s%s%s. Right-click or F2 to rename", bad.c_str(), name.c_str(), port.empty() ? L"" : L", USB port ", port.c_str());
            ((NMTTDISPINFOW *)lp)->lpszText = tip;
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_full) toggleFull();
        if (wp == VK_F11) toggleFull();
        return 0;
    case WM_ENDSESSION:  // Windows shuts down and ends this program right after: stop the camera first, or its red light stays on
        if (wp) {
            g_quit = g_darkStop = true;
            KillTimer(hwnd, TIMER_MIC), closeMic();  // the clean-up blinks the light while it hears something
            WaitForSingleObject(g_video, 3000);
            if (g_darkThread.joinable()) WaitForSingleObject(g_darkThread.native_handle(), 1000);
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_MIC);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR args, int show) {
    g_inst = inst;
    if (!wcsncmp(args, L"/names", 6)) {  // the setup, its uninstaller, or this app again, as administrator. PowerShell 5 adds a space at the end.
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return windowsNames(true, wcsstr(args, L"off") != nullptr) ? 0 : 1;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // One window: a second start brings the first one forward.
    HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\PS3EyeCameraSettingsApp");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND w = FindWindowW(L"PS3EyeCameraApp", nullptr)) {
            ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
        }
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_LINK_CLASS};
    InitCommonControlsEx(&icc);
    HICON big = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON smallIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    WNDCLASSEXW vc = {sizeof vc, CS_DBLCLKS, viewProc, 0, 0, inst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"PS3EyeView"};
    RegisterClassExW(&vc);
    WNDCLASSEXW wc = {sizeof wc, 0, mainProc, 0, 0, inst, big, LoadCursor(nullptr, IDC_ARROW), (HBRUSH)(COLOR_BTNFACE + 1), nullptr,
                      L"PS3EyeCameraApp", smallIcon};
    RegisterClassExW(&wc);
    int at[4] = {CW_USEDEFAULT, CW_USEDEFAULT, 1200, 760};
    // Started by itself (TIMER_SCALE): made on the display where it was, so that it has that one's size from the start.
    const bool again = swscanf_s(args, L"/at %d %d %d %d %d", at, at + 1, at + 2, at + 3, &g_tab) == 5;
    HWND hwnd = CreateWindowExW(0, L"PS3EyeCameraApp", kTitle, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, at[0], at[1], at[2], at[3], nullptr, nullptr, inst, nullptr);
    g_dpi = GetDpiForWindow(hwnd);
    if (again) TabCtrl_SetCurFocus(FindWindowExW(g_panelDlg, nullptr, WC_TABCONTROLW, nullptr), g_tab);
    std::thread video(videoLoop);
    g_video = video.native_handle();
    std::thread draw(drawLoop);
    ShowWindow(hwnd, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (m.message == WM_KEYDOWN && (m.wParam == VK_ESCAPE || m.wParam == VK_F11) && (g_full || m.wParam == VK_F11)) {
            SendMessageW(hwnd, WM_KEYDOWN, m.wParam, m.lParam);
            continue;
        }
        if (m.message == WM_KEYDOWN && m.wParam == VK_F2 && !g_full) { renameShown(); continue; }
        const int cameras = TabCtrl_GetItemCount(g_camera);
        if (m.message == WM_KEYDOWN && m.wParam == VK_TAB && GetKeyState(VK_CONTROL) < 0 && cameras) {  // the next camera, as in a browser
            TabCtrl_SetCurFocus(g_camera, (TabCtrl_GetCurSel(g_camera) + (GetKeyState(VK_SHIFT) < 0 ? cameras - 1 : 1)) % cameras);
            continue;
        }
        if (m.message == WM_KEYDOWN && m.wParam == 'C' && GetKeyState(VK_CONTROL) < 0) { copyPicture(); continue; }  // no text to copy in this window
        if (g_panelDlg && IsDialogMessageW(g_panelDlg, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    g_quit = g_darkStop = true;
    video.join(), draw.join();
    if (g_darkThread.joinable()) g_darkThread.join();
    if (g_whoThread.joinable()) g_whoThread.join();
    if (g_fixThread.joinable()) g_fixThread.detach();
    if (g_sleepThread.joinable()) g_sleepThread.detach();  // the script finishes by itself
    g_test.stop();
    closeMic();
    CoUninitialize();
    CloseHandle(once);
    if (g_again) {
        wchar_t exe[MAX_PATH], line[MAX_PATH + 100];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        swprintf_s(line, L"\"%s\" /at %ld %ld %ld %ld %d", exe, g_spot.left, g_spot.top, g_spot.right - g_spot.left, g_spot.bottom - g_spot.top, g_tab);
        STARTUPINFOW si = {sizeof si};
        si.dwFlags = STARTF_USESHOWWINDOW, si.wShowWindow = g_max ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        PROCESS_INFORMATION pi;
        if (CreateProcessW(exe, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    }
    return 0;
}
