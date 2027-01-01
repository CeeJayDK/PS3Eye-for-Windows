// Camera settings, kept in HKCU\Software\PS3 Eye Camera so every app (32- and 64-bit) and
// the settings dialog share them. A streaming filter watches the key and applies changes live.
// Saves also update a shared copy in HKLM\SOFTWARE\PS3 Eye Camera (and dark frames in %ProgramData%), when
// install-driver.ps1 -FrameServer has made one; under a service account (Frame Server) that copy is what is read.
#pragma once
#include <windows.h>
#include <string.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace ps3eye {

// The sensor's own automatic white balance does nothing in raw Bayer mode, so automatic is ours.
enum WhiteBalance { kWbManual = 0, kWbAuto = 1, kWbKelvin = 2 };
enum FlickerMode { kFlickerOff = 0, kFlickerAuto = 1, kFlicker50 = 2, kFlicker60 = 3 };  // auto: by the Windows region

enum MicNoise { kMicNoiseOff = 0, kMicNoiseEach = 1, kMicNoiseMix = 2, kMicNoiseNeural = 3 };  // on each microphone, or cheaper: on their average; RNNoise on it

struct Settings {
    // Sensor (written to the camera's registers)
    int autoExposure = 1;      // AutoControl
    int exposure = 240;        // 0-508 sensor lines, of a frame's 510 (278 at 320x240); the whole frame has its own dark stripes
    int gain = 32;             // 0-79, with manual exposure: the sensor's gain, 1x to 31x (gainOf)
    int lift = 100;            // 100-775 %, with manual exposure: digital gain after the noise filter (Processor::setLift)
    int antiFlicker = 1;       // FlickerMode: exposure in whole cycles of mains-powered light
    int flickerSoft = 1;       // with anti-flicker: longer exposure allowed, the light's bands removed in software
    int flickerTube = 1;       // with that, above 50 fps: the once-a-mains-cycle part of tube light too, area by area (TubeLight)
    int keepBright = 0;        // bright parts keep detail up to twice as far (Camera::reserveOf), for a little less contrast there
    int hdr = 0;               // two exposures in turn, put together (Camera::plan, Processor::merge): bright parts keep detail
    int quick = 0;             // automatic exposure shorter, with more gain, while something moves fast (Motion)
    int lowLatency = 0;        // tracking and lag measurement: automatic exposure kept under 2 ms, no anti-flicker, no noise filter
    int compress = 0;          // the camera sends JPEG, a sixth of the data, in the dark a third (Camera::squeezed): for several cameras on one USB hub
    int whiteBalance = kWbAuto;  // WhiteBalance
    int kelvin = 5000;         // 2000-10000, with kWbKelvin
    int red = 128, green = 128, blue = 128;  // 0-255 channel gains, with kWbManual; blue to 444 (Camera::kMaxBlue)
    int wbSpeed = 50;          // 1-100: how fast automatic white balance follows (lower: steadier in dim light)
    // Picture (done in software: in raw Bayer mode the sensor's own DSP controls do nothing)
    int brightness = 0;        // -100..100
    // MonitorMage's grading (Processor::curve). Contrast and pivot are another view of shadows and highlights,
    // which make the curve: linkTone() keeps them together.
    int adjust = 1;            // 0: the picture adjustments (brightness to hue, and sharpen) are off, to compare
    int tone = 100;            // 0..200 %: how far from the sensor's own flat curve to that of a Canon or Nikon (Processor)
    int autoLevels = 0;        // the two below follow the picture (Processor::findLevels), so that it uses the whole range
    int blackPoint = 0;        // 0..120: this code becomes black
    int whitePoint = 255;      // 135..255: and this one white
    int contrast = 100;        // 0..200, 100 for none
    int pivot = 50;            // 20..80: more is brighter; contrast leaves the tone at 100 - pivot % where it is
    int shadows = 0, highlights = 0;  // -100..100
    int warmth = 0, tint = 0;  // -50..50: over 0 warmer, greener
    int gamma = 100;           // 50..200: midtones; output = input ^ (100 / gamma)
    int saturation = 100;      // 0..300 %
    int demosaic = 1;          // 1: sharper, following edges (Processor::toGreen), 0: bilinear
    int sharpen = 2;           // CeeJay's LumaSharpen, after the adjustments: 0 off, else its pattern: 1 normal, 2 wider, 3 pyramid
    int sharpness = 65;        // 10..300 %: its strength
    int sharpLimit = 35;       // 5..200, in thousandths of the whole range: the most a pixel may change, which keeps halos away
    int vibrance = 0;          // -100..100 %: saturation for colours that have little, less the more a colour has (SweetFX)
    int hue = 0;               // -180..180 degrees
    int mirror = 0, flip = 0;
    int denoise = 0;           // temporal noise filter on/off
    int denoiseStrength = 50;  // 1..100
    int denoiseAuto = 1;       // as many frames as the light needs (Processor::begin); strength then says how calm the picture is to be
    int shading = 1;           // lens shading correction, from the saved calibration or the built-in one
    int shadingStrength = 6;   // 0..100 % (chosen by eye with the built-in calibration)
    int darkFrame = 1;         // subtract the captured dark frames (fixed pattern), when there are some for the mode
    // Microphone (done by the microphone effect, micapo.cpp)
    int micClean = 1;          // 0: apps get the four microphones as they are
    int micNoise = 3;          // MicNoise (chosen by ear, with this strength)
    int micStrength = 25;      // 0..100: noise suppression, see MicClean::floorDb and over
    int micVoice = 1;          // high-pass that removes rumble; off for music
    int micCutoff = 100;       // Hz, with micVoice
    bool operator==(const Settings &o) const { return memcmp(this, &o, sizeof o) == 0; }  // all ints, no padding
    bool operator!=(const Settings &o) const { return !(*this == o); }
};

struct Field { const wchar_t *name; int Settings::*p; int min, max; };
extern const Field kFields[];
extern const int kNumFields;

// After `changed` got a new value: contrast and pivot set shadows and highlights, and those two set contrast and pivot.
void linkTone(Settings &s, int Settings::*changed);

// Every camera has settings of its own, its microphones' too. `camera`: cameraOn(); empty while it isn't known. What a camera has no
// value of its own for comes from what is saved without a camera (until version 1.1.7 that was for all), else it is the default.
Settings loadSettings(const std::wstring &camera);  // values clamped
void saveSettings(const Settings &s, const std::wstring &camera);
void shareSettings();  // copies everything of this user's to the shared copy in HKEY_LOCAL_MACHINE, once that exists

// Lens shading calibration: a gain per Bayer phase ((y&1)*2 + (x&1)) on a grid of cells over
// the whole picture, Q12. Stored as a binary value next to the settings.
constexpr int kShadeW = 16, kShadeH = 12, kShadeN = 4 * kShadeW * kShadeH;
bool loadShading(uint16_t map[kShadeN], const std::wstring &camera);  // the saved calibration, else the built-in one
bool ownShading(const std::wstring &camera);                          // a calibration of this PC's own is saved
void saveShading(const uint16_t map[kShadeN], const std::wstring &camera);
// Dark frames: per mode (width and frame rate), the mean raw frame with the lens covered at gain 0 and at gain 63, at the
// longest exposure and the raised black level, with the sensor's gamma undone (Camera::linear), Q6 (x64). Files in %LOCALAPPDATA%\PS3 Eye Camera\dark.
// `camera`: cameraOn(), as every sensor has its own pattern.
struct DarkMaps {  // everything Q6, in Camera::linear's values
    std::wstring camera;
    int w = 0, h = 0, fps = 0;
    int16_t black[2][4] = {};     // the black level at gain 0 and 63, per Bayer position (G R / B G)
    // The pattern around it at gain 63. Part of it belongs to the pixel (w x h). In the fast modes another part, as strong, belongs
    // to the row being reset while a row is read, so it slides with the exposure: pixel (x, y) has sliding[(y + exposure lines) %
    // lines][x] (measured 23 December). lines: rows in `sliding`, 0 without.
    int lines = 0;
    std::vector<int16_t> fixed, sliding;
    bool bias = false;  // from bias frames: only what the electronics add (captureBias). Used until there are dark frames
};
bool loadDark(const std::wstring &camera, int w, int fps, DarkMaps &m);  // false: none (or damaged) for this mode
bool saveDark(const DarkMaps &m);  // in quarters of a code; dark frames replace the mode's bias frames
void tidyDark();                   // packs what older versions saved, and deletes what no mode uses; takes a second the first time
int darkCount(const std::wstring &camera, bool bias = false);  // modes with dark frames, or with bias frames
bool hasDark(const std::wstring &camera, int width, int fps);     // either of them
enum DarkState { kDarkMissing, kDarkBias, kDarkDamaged, kDarkSaved };  // kDarkBias: only bias frames
DarkState darkState(const std::wstring &camera, int width, int fps);  // reads the files, so it knows a damaged one
int darkRate(int width, int fps);                                 // whose dark frames a mode uses
inline bool darkFits(int black) { return black > 16 * 64 && black < 20 * 64; }  // a black level at gain 0 (Q6)
// What every pixel shows too much or too little in dim light: nothing without light, about half a code from a light of 5 on, and it changes
// slowly from there. It goes by the light the pixel got, whatever the exposure time (measured 29 December). So it is kept for these amounts
// of light, codes above black at gain step kPixelStep, in 1/32 codes there: level by level, each 640 x 480.
constexpr int kPixelLevels = 6, kPixelStep = 32;
constexpr float kPixelLight[kPixelLevels] = {0.6f, 1.2f, 2.4f, 4.8f, 9.6f, 19.2f};
bool loadPixels(const std::wstring &camera, std::vector<int8_t> &map);  // false: none saved
bool savePixels(const std::wstring &camera, const std::vector<int8_t> &map);
bool hasPixels(const std::wstring &camera);

// Which camera it is, whatever port it is on. A PS3 Eye has no serial number, but its sensor tells it apart (Camera::recognise): by the
// pattern of the rows that never see light, whatever the lens sees, or, until those are saved, by its specks: they are in the dark or
// bias frames of 640 x 480 at 60 fps. The name is the port it was first seen on, or one made up.
std::wstring cameraOn(const std::wstring &port, bool *sure = nullptr);  // port: cameraId(). sure: recognised since it was plugged in
void rememberCamera(const std::wstring &port, const std::wstring &camera);
// What the automatic parts found for a camera when it was last used, so that it starts there and not from scratch.
struct Kept {
    double light = 0, extra = 1, most = 0;   // AutoControl's exposure_, extra_ and most_, as seconds x gain, so for any mode; light 0: not known
    int less = 0;                            // Camera::AutoValues
    double red = 0, green = 0, blue = 0;     // green 0: not known
    double black = 0, white = 255, room = 0.35;  // Processor's levels
    double top = 1;                          // and its toneTop_
};
Kept keptFor(const std::wstring &camera);
void keep(const std::wstring &camera, const Kept &k);
std::vector<float> specks(std::vector<float> picture);  // of 640 x 480, any unit: what single pixels differ from those around them
// Whose specks these are. last: whom the port had before; taken if none fits, unless its own specks are known and are others: then a new name.
std::wstring whoseSpecks(const std::vector<float> &own, const std::wstring &last, double *match = nullptr);
bool anySpecks();  // some camera's are known
std::vector<int16_t> maskedPattern(std::vector<float> rows);  // of the first 7 rows of Camera::whole, any unit: what is the camera's own
std::wstring whoseMasked(const std::vector<int16_t> &own, const std::wstring &last, double *match = nullptr);  // empty: nobody's we know
bool hasMasked(const std::wstring &camera);
bool saveMasked(const std::wstring &camera, const std::vector<int16_t> &own);
std::wstring newCameraName();
int cameraNumber(const std::wstring &camera);  // 1, 2...: kept, the lowest free one for a new camera
std::wstring cameraNumbered(int number);       // whose that is, attached or not; empty: nobody's
std::wstring givenName(const std::wstring &camera);  // the user's own name for it, or empty. See names.h
void giveName(const std::wstring &camera, const std::wstring &name);
// The list of DirectShow programs has an entry per camera, by its number. The first kAlways are always there; the settings app adds one for
// each further camera it sees (nameEntry), so nobody has 16 in every program's list.
// shortcut: 16; for more, add to g_Templates in filter.cpp. Media Foundation programs, the settings app and the microphones have no limit.
constexpr int kListed = 16, kAlways = 2;
std::wstring entryKey(int number);   // 1...kListed: its key in the list
std::wstring entryClass(int number); // and its class: "{...}"
bool isListed(int number);           // in this user's list
int entryFor(const std::vector<int> &numbers, int entry);  // which of the attached cameras, by their numbers, belongs to an entry (1...); -1: none

// The camera picked in the settings app (cameraOn), which it shows first again next time.
std::wstring chosenCamera();
void chooseCamera(const std::wstring &camera);

// A calibration asked for by the settings dialog and done by the app that streams. The
// streaming filter sets the result.
enum Calibration { kCalIdle = 0, kCalRequested = 1, kCalTooBright = 2, kCalTooDark = 3, kCalDone = 4 };
int calibration(const std::wstring &camera);
void setCalibration(int state, const std::wstring &camera);

// Signals `event` whenever the settings key changes (thread-free: RegNotifyChangeKeyValue).
// The camera is sending video, one frame every so many samples of its microphone; 0: it stopped. For the microphone effect, which takes
// the whine of just that away (micclean.h). In Windows' camera service it may not be kept; the effect then listens for it.
void tellVideo(const std::wstring &camera, double period);
double videoOf(const std::wstring &camera);

class SettingsWatch {
public:
    SettingsWatch();
    ~SettingsWatch();
    HANDLE event() const { return event_; }
    void rearm();  // call after each signal, before reading the settings
private:
    HKEY key_ = nullptr;
    HANDLE event_ = nullptr;
};

} // namespace ps3eye
