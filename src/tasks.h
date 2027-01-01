// Work done on each camera frame besides making the picture, shared by the DirectShow filter
// and the settings window: a lens shading calibration the settings window asked for, and
// (filter only) handing raw frames to the settings window for its preview while an app has
// the camera.
#pragma once
#include <functional>
#include <windows.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "image.h"
#include "ps3eye.h"

namespace ps3eye {

// Tells the picture code how the frame that comes next was taken. Every program that makes pictures calls it before begin().
inline void follow(Processor &p, const Camera::Live &now) {
    p.setLift(now.total()), p.setSqueezed(now.squeezed);
    const int white[3] = {now.red, now.green, now.blue};
    for (int c = 0; c < 3; c++) p.blackUnsure[c] = (float)(0.4 + 0.15 * gainOf(now.gain) * white[c] / 128);  // measured 1 January 2027 at 1x to 8x
    p.setExposure(now.lines, now.turn, now.light, now.own, now.redTimes, now.blueTimes, now.asked());
}

namespace preview {
constexpr wchar_t kMapping[] = L"Local\\PS3EyeCameraPreview";  // made by the settings window
constexpr wchar_t kEvent[] = L"Local\\PS3EyeCameraPreviewFrame";
constexpr uint32_t kMagic = 0x42455951;  // changes with the layout, so an older filter still loaded in an app writes nothing
constexpr int kMaxW = 640, kMaxH = 480;
struct Header {
    uint32_t magic, capacity;   // set by the reader: bytes of frame data after the header
    volatile LONG seq;          // writer: odd while it writes a frame
    int32_t w, h, fps;
    volatile LONG64 readerTick; // reader: GetTickCount64() of its last look; writers stop 3 s after
    wchar_t app[64];            // the streaming program's file name
    int32_t wb[3];              // white balance gains in use (red, green, blue); 0: unknown
    wchar_t camera[64];         // set by the reader: the camera (cameraId) it wants to see
    int32_t exposure, gain;     // exposure and gain in use, in the sliders' terms
    float lift, reserve;        // Camera::Live
    int32_t lines, turn;
    float light, own, redTimes, blueTimes;
    int32_t squeezed;
};
constexpr DWORD kSize = sizeof(Header) + kMaxW * kMaxH;
}

// Writes frames into the settings window's mapping while it exists and is being read.
class PreviewWriter {
public:
    ~PreviewWriter() { close(); }
    void frame(const uint8_t *bayer, int w, int h, int fps, const Camera &cam, const Camera::Live &live);
private:
    void close();
    HANDLE map_ = nullptr, event_ = nullptr;
    preview::Header *hdr_ = nullptr;
    int wait_ = 0;  // frames until the next look for a reader
};

// The settings window's side.
class PreviewReader {
public:
    ~PreviewReader();
    bool create();
    void want(const std::wstring &camera);  // whose frames to get
    // Waits up to timeoutMs for a new frame; copies it into out (w*h raw Bayer).
    // live: the streaming app's exposure, gain and white balance (green 0: unknown).
    bool read(std::vector<uint8_t> &out, int &w, int &h, int &fps, std::wstring &app, Camera::Live &live, DWORD timeoutMs);
    bool narrow() const { return narrow_; }  // Camera::kNarrow
    uint64_t id() const { return (uint32_t)lastSeq_ / 2; }  // of the frame just read: counts the app's frames
private:
    HANDLE map_ = nullptr, event_ = nullptr;
    preview::Header *hdr_ = nullptr;
    bool narrow_ = false;
    LONG lastSeq_ = 0;
    int lastTurn_ = 0;
    bool same_ = false;  // as BothKinds
};

// Average luminance and colour statistics of a raw frame's middle, for tests and the app.
struct RawStats { double y, clipped, logR, logB; int top, peak; double both; int peaks[3]; double dim; float over[256]; };  // over: how much of the picture has a colour of this raw code or more;  // dim: y with nothing counted as brighter than half; top: 0.2 % of the raw frame is brighter; peak: 0.05 %; both: two colours are blown out there; peaks: of green, red, blue
RawStats rawStats(const uint8_t *bayer, int w, int h, const uint8_t (*lift)[4096] = nullptr);  // lift: Processor::liftCurve for green, red and blue, without one 1; the rest is of the raw frame

// How fast things move, from one raw frame to the next made with the same exposure and gain: means of 8 x 8 pixels (4 x 4 at 320 x 240),
// windows of 8 x 6 of those, each looked for up to 8 further. What only changes its brightness (a screen, a lamp) fits no better elsewhere.
class Motion {
public:
    double frame(const uint8_t *bayer, int w, int h, int made);  // cells a frame, of the fastest thing that several windows agree on; -1: nothing to compare with. made: what the exposure and gain were
private:
    static constexpr int kW = 80, kH = 60, kFar = 8, kAgree = 6;
    std::vector<uint8_t> was_;
    int made_ = -1;
};

// Our automatic exposure and gain (with anti-flicker: whole cycles of mains-powered light) and white balance (gains that make
// near-grey parts of the picture grey), from raw frame statistics. The sensor's own white balance does nothing in raw Bayer
// mode, and its automatic exposure knows nothing about 50/60 Hz light and goes for gain that adds nothing but blown-out parts.
class AutoControl {
public:
    void frame(const uint8_t *bayer, int w, int h, int fps, Camera &cam, const Settings &s, const Camera::Live *made = nullptr);  // made: for tests, instead of cam.live()
    static int mainsHz(const Settings &s);  // 50 or 60; 0 when anti-flicker is off
    // Rows per light cycle when the light's bands are to be removed in software (Processor::setLight), else 0: needs
    // flickerSoft and anti-flicker on, and bands that move from frame to frame (at 50 fps under 50 Hz light they
    // stand still, so they can't be told from the scene; there whole-cycle exposure fills the frame anyway).
    static double bandPeriod(const Settings &s, int width, int fps);
    // White balance gains (red, green, blue: 128 is 1x, blue up to Camera::kMaxBlue) for light of `kelvin`.
    static void kelvinGains(int kelvin, double rgb[3]);
    // The light colour (in 100 K steps) whose gains best match these white balance gains.
    static int kelvinOf(int red, int green, int blue);
    // Red/green and blue/green gain ratios that made a 2700 K bulb's light grey (measured).
    const Camera::AutoValues &sent() const { return sent_; }  // last values asked for
    void resume(Camera &cam, const Settings &s, const Kept &k, int w, int fps);  // starts over from there, for this mode; the camera is started next
    void keep(Kept &k) const;                                    // puts in what it has found
    // shortcut: measured once (18 December, bulb plus some daylight); recheck with white paper under the bulb alone.
    static constexpr double kRefRedOverGreen = 46.0 / 67, kRefBlueOverGreen = 255.0 / 67;
private:
    static double mostLines(int lines, int fps, const Settings &s);
    // Whether two exposures in turn help in this light. The long one is always a whole frame, so when that is `times` what the picture needs,
    // more burns out in it than would in a picture of the right brightness, and only the few rows of the darker one are left to show it. Near a
    // lamp that gave blue and yellow rings. A window fills as much in both. `had`: this frame's light, likewise. Asked only up to kSlow fps:
    // from 25 up the lamp's detail is worth more than the slight blue of the darkest parts (30 December).
    static bool helps(const RawStats &st, double had, double times, bool on);
    static constexpr int kSlow = 24;
    static void divide(Camera::AutoValues &v, double total, double most, int w, int fps, int lines, double maxLines, const Settings &s);  // light into exposure, gain and lift
    static constexpr double kMostGain = 4, kMostLift = 7.75, kColourBy = 1.5;
    static constexpr double kHelps = 1.5, kHelpsStill = 1.8;  // how many times as much of the picture may burn out in the long one
    double rate_ = 0;                  // rows a second, 0: not resumed
    double exposure_ = 0;              // lines x gain x lift; 0: not started
    struct Wanted {  // the light the scene asks for (logarithm of exposure_) and its change per frame: a Kalman filter over what each frame says
        double is = 0, rate = 0, a = 1, b = 0, c = 0;  // a, b, c: how unsure it is of them
        int odd = 0;                                   // frames in a row that say something else entirely
        bool see(double says, double noise, double frames);  // false: too odd to believe yet
    } wanted_, full_, wantsRed_, wantsBlue_;  // full_: the sensor's light that brings the brightest parts close to white; the last two: the gain the scene asks for, against green's
    double longWants_ = 0;             // what the last long frame says
    bool known_ = false;               // the camera uses values of ours, so its Live is true
    bool gliding_ = false;             // small corrections are made in small steps until it is hit, not in one that shows
    double extra_ = 1;                 // times more light than exposure_, as the scene has nothing that blows out
    bool vain_ = false;               // something is over white, but two exposures would not help
    Motion motion_;
    int quick_ = 1, wasQuick_ = 1, still_ = 0;  // the exposure is shortened this many times (1, 2 or 4) as something moves; frames since it last had to be
    int blown_ = 0;                    // frames in a row with large parts blown out: one alone is a flash
    double most_ = 0;                  // the most lines x gain the sensor may use now
    double r_ = 100, g_ = 128, b_ = 200;  // white balance gains, as found so far
    bool wbMoving_ = false;           // correcting until the average error is small, then holding
    int tick_ = 0;
    bool up_ = false;                 // what calm_ counts is more, not less
    int calm_ = 0;                    // with Settings::hdr: frames in a row that say one exposure is enough, or not enough, or that the darker one should be another
    struct Look { uint8_t lut[3][4096]; double lift = 0, red = 0, blue = 0; } look_[2];  // the picture as apps see it, see rawStats; [1]: of a long frame
    RawStats long_ = {};              // the last long frame's, when it shows the picture as one exposure would
    bool haveLong_ = false;
    float longLight_ = 1;              // its Live::light
    Camera::AutoValues sent_;
};

// Dark frame capture, lens covered: the mean raw frame at gain 0 and gain 63, at the longest exposure automatic uses (at 640x480
// 75 fps part of the pattern changes with the exposure, and automatic exposure raises the gain only once it is there). A
// mode is saved as soon as it is done. progress several times a second; return false to stop.
enum DarkResult { kDarkDone, kDarkTooBright, kDarkFailed, kDarkStopped, kDarkTooDark, kDarkUnsteady, kDarkUneven };  // the last three: capturePixels
void splitDark(const std::vector<std::vector<float>> &maps, const std::vector<int> &exposures, int lines, DarkMaps &m);  // fills m.fixed, m.sliding
typedef std::pair<int, int> DarkMode;       // width, fps
typedef std::vector<DarkMode> DarkModes;
DarkModes darkModes();                      // every one: large pictures before small, fast before slow
DarkMode darkMode(int width, int fps);      // the one whose dark frames this mode uses
void darkOrder(const std::wstring &camera, DarkModes &modes, DarkMode now);  // those without dark frames first; of either, `now` first
double darkSeconds(const DarkModes &modes);  // about how long they take
DarkModes biasModes(const std::wstring &camera);  // what apps are offered and has neither dark nor bias frames
struct DarkProgress { int percent, width, fps, mode, modes; };  // mode: the how manieth of modes, from 1
int captureDark(Camera &cam, const DarkModes &modes, const std::function<bool(const DarkProgress &)> &progress, bool bias = false);
// With `bias` the lens may stay open: about 5 seconds a mode at 1 and 5 rows of exposure, for what the electronics add. biasMap makes
// m.fixed of it: a, b the mean of either half of the frames at 1 row, c of half as many at 5 rows. The light, a quarter of what the
// 4 rows more brought, is taken out, and so is what the two halves show to be chance. pixels: false for rows and columns only.
bool biasMap(const std::vector<float> &a, const std::vector<float> &b, const std::vector<float> &c, bool pixels, DarkMaps &m);  // false: too bright

// Learns what every pixel shows of its own in dim light (kPixelLight), with the lens flat on a dim white screen: about a minute, the
// same for every mode. It picks the exposures by itself. kDarkUnsteady: the light changed meanwhile; kDarkUneven: something can be seen.
int capturePixels(Camera &cam, const std::function<bool(const DarkProgress &)> &progress);
// means: 640 x 480 pictures of that at growing exposures (codes, black at 16) -> the map. Returns how alike neighbours are in the brightest: 0 for pixels' own.
double pixelMap(const std::vector<std::vector<float>> &means, std::vector<int8_t> &map);

class FrameTasks {
public:
    explicit FrameTasks(bool share) : share_(share) {}
    // Around a camera's use: before each Camera::start (cam null: another app has it, and `camera` is shown from there), and before it is let go.
    void begin(Camera *cam, Processor &proc, const std::wstring &camera, int w = 0, int fps = 0);
    void end(const Processor &proc);
    void settingsChanged(const std::wstring &camera);  // first, and after the settings key or the camera changed: picks up a calibration request
    void frame(const uint8_t *bayer, int w, int h, int fps, Camera *cam);  // cam: nullptr if not ours
private:
    bool share_;
    Settings s_;
    std::wstring camera_, of_;  // of_: whose auto_ is
    AutoControl auto_;
    PreviewWriter preview_;
    ShadingCalibrator cal_;
    bool calibrating_ = false;
};

} // namespace ps3eye
