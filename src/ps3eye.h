// PS3 Eye (OV534 bridge + OV7725 sensor) over Windows' own WinUSB API.
// Ported from inspirit/PS3EYEDriver (third_party/PS3EYEDriver/src/ps3eye.cpp; MIT for new
// code, GPLv2 for the parts derived from Linux gspca ov534.c) - libusb replaced by WinUSB.
#pragma once
#include <windows.h>
#include <winusb.h>
#include <stdint.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "jpegin.h"
#include "settings.h"
#include "usb.h"

namespace ps3eye {

// Dark frame offsets for gain, white balance and exposure `key` (gain | blue boost << 6 | red << 8 | green << 16 | blue << 24 |
// exposure lines << 32): per pixel, what to take away from Camera::linear's value (Q6) so that black comes out at kBlackIn.
std::vector<uint32_t> hotPixels(const DarkMaps &m);
void fillHot(uint8_t *p, int w, const std::vector<uint32_t> &hot, size_t &at, uint32_t ready);  // from `at` on, those whose neighbours are there
void darkOffsetsFor(const DarkMaps &m, uint64_t key, int16_t *off, const float (*steps)[64] = nullptr);  // steps: see squeezeDark
void squeezeDark(int16_t *off, int w, int h, const int black[4], const float steps[2][64], const double noise[2]);  // noise: codes, by table
constexpr double kDarkNoise = 0.55;  // of one dark frame without gain, in codes, white balance even
// Q6. Frames keep black at 16 of 256: noise goes both ways, and with black near 0, where the sensor puts it by itself, 15 % of the
// dark pixels were cut off at 0 at 4x gain, which made the dark parts brighter and coloured (measured 24 December). The last step before
// the picture (Processor::setLift) brings it down to 2.3, code 8.
static constexpr int kBlackIn = 1024, kBlackOut = 147;
// The sensor's gain in steps: 0-15 is 1x to 1.94x, 16-31 2x to 3.88x and so on, to 79: 31x.
double gainOf(int step);
int stepOf(double gain);  // the nearest step
// Takes away what every pixel shows of its own in dim light (kPixelLight). at: by Bayer position and light in quarter codes, where between
// the levels that is (<< 9 | 256ths); times: from the map's unit to linear codes (Q6), Q8.
struct EvenPixels { uint16_t at[4][1024]; int times[4]; };
void evenPixelsFor(uint64_t key, EvenPixels &e);  // key: as darkOffsetsFor
void spreadPixels(const std::vector<int8_t> &map, int w, std::vector<int8_t> &by);  // for pictures w wide: kPixelLevels + 1 numbers per pixel, no light first
// Raw codes from..from + len of a picture, less the dark offsets and that. off and by: the whole picture's.
void evenPixels(const uint8_t *in, int from, int len, int w, const int16_t *off, const int8_t *by, const EvenPixels &e, uint8_t *out);
inline int gainStep(int old) { return old < 16 ? old : old + 16; }  // from the scale of the measurements until 23 December: 0-63, without 2x to 3.9x
double darkShareOf(int step, bool blueBoost);  // the pattern's strength at a gain step, against the highest
bool usualRows(DarkMaps &m);  // fills m.fixed with the row pattern every PS3 Eye has in this mode; false: none known
double darkWbScale(int x);  // a white balance gain register's effect on the dark signal, against 128

void whoIsWho();  // looks which attached camera is which, where that isn't sure
std::vector<std::wstring> camerasInOrder();  // listDevices(), the one picked in the settings app first; looks which is which if need be
std::wstring cameraFor(int entry);  // the path of the camera that belongs to an entry of the DirectShow list (entryFor), or empty

// Of two exposures in turn a program that is too slow for every frame could get the long one each time, and what that leaves blown
// out would flash. So after two of a kind it waits for the other: `suits` for a frame to be taken now.
struct BothKinds {
    uint64_t last = 0;
    bool same = false;
    bool suits(uint64_t id) const { return !same || (id - last) % 2; }
    void taken(uint64_t id) { same = (id - last) % 2 == 0, last = id; }
};

class Camera {
public:
    ~Camera() { close(); }
    bool open(const std::wstring &path);  // also starts the control thread
    void close();
    bool isOpen() const { return usb_ != nullptr; }
    const std::wstring &id() const { return id_; }  // cameraId() of the camera opened last: its port
    // Which camera it is (cameraOn), for its dark frames. Once after it was plugged in, the PC started or slept, start() looks at its
    // masked rows and specks: half a second of video with the lens as it is. Otherwise it is remembered.
    const std::wstring &camera() const { return camera_; }
    void recognise();

    // width 640, 320, or kNarrow; fps is rounded down to a rate the sensor has (see rateFor). kNarrow: the frames are still 640 wide, but the
    // outer 32 columns on either side are not the camera's: they mirror the ones beside them. For showColumns() to leave out.
    static constexpr int kNarrow = 576;
    bool start(int width, int fps);
    void stop();
    bool dead() const { return dead_; }  // the stream stopped by itself: unplugged, or it sends nothing any more

    // Waits up to timeoutMs for a frame newer than the last one taken and lends it out until
    // the next call: Bayer GRBG, width*height bytes, plus the QPC time its last USB transfer
    // completed. Returns nullptr on timeout or when the stream died.
    const uint8_t *takeFrame(int64_t *qpc, DWORD timeoutMs, uint64_t *id = nullptr);  // id: counts all frames, also missed ones

    // Row by row, for the lowest latency: beginFrame lends out the newest frame as soon as it
    // starts arriving (or a complete one not begun yet); waitRows waits until at least `rows`
    // of its rows are in and returns how many are: height() once complete (then *qpc is set),
    // -1 if the frame was dropped, the stream died or nothing arrived in time.
    const uint8_t *beginFrame(uint64_t *id, DWORD timeoutMs);
    int waitRows(uint64_t id, int rows, int64_t *qpc, DWORD timeoutMs);

    // Two cameras' black level with kBlackTarget at gain 0, and at the highest (Q6, 1 January 2027): lower the faster the rows are read.
    static constexpr int16_t kFlatBlack = 1168;
    static int16_t flatBlackHigh(int w, int fps) { return w == 640 ? (fps >= 130 ? -64 : fps >= 110 ? 576 : fps >= 90 ? 950 : 1250) : fps > 300 ? 510 : fps > 225 ? 850 : 1250; }
    static int rateFor(int width, int fps);  // the rate start() would use
    static double exactRate(int width, int fps);  // the same with its fraction (33 is 33.3)
    static std::vector<int> rates(int width);  // every frame rate the camera has at this width, fastest first
    int width() const { return w_; }
    int widen(const uint8_t *&data, int len);  // of narrow rows, as they arrive; public for the tests
    // The bridge chip's JPEG encoder, which nobody used in this camera, works on raw pictures too (measured 31 December): 47 KB instead of
    // 307 at 640 x 480, and at the worst, in the dark at the highest gain, 140. For Settings::compress, and for 640 x 480 at 150 fps, which
    // USB can't take otherwise. One picture is 3.2 codes off instead of 2.7. Never what is measured: dark, flat and masked rows.
    static constexpr int kSqueezedOnly = 150;  // that rate; without compression it is 135
    bool squeezed() const { return squeezed_; }
    int askedWidth() const { return asked_; }  // what start() was given
    int height() const { return h_; }
    int fps() const { return fps_; }
    std::atomic<uint64_t> badFrames{0};  // frames lost to short, long or broken payloads
    static int transferBytes;  // size of each queued bulk read (512 KB queued in all); a test setting, set before start()
    // Noise tests only: register bits start() writes over the mode's own values, before the first frame. They stay until open().
    struct TestReg { bool bridge; uint8_t reg, val, mask; };
    static std::vector<TestReg> testRegs;
    void testWrite(uint8_t reg, uint8_t val, uint8_t mask) { std::lock_guard<std::recursive_mutex> lk(usbLock_); sccbWrite(reg, (uint8_t)((sccbRead(reg) & ~mask) | (val & mask))); }  // the same, while streaming
    uint8_t testRead(uint8_t reg) { return sccbRead(reg); }
    // CPU time of the USB reader thread so far, in ms (kernel, user): for measuring the transfer path.
    void readerCpu(double &kernelMs, double &userMs) {
        FILETIME c, e, k, u;
        kernelMs = userMs = 0;
        if (reader_.joinable() && GetThreadTimes(reader_.native_handle(), &c, &e, &k, &u))
            kernelMs = (((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) / 1e4, userMs = (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime) / 1e4;
    }

    // The sensor fields of Settings are stored at once and written to the sensor by the
    // control thread, so callers and frame delivery never wait for USB control transfers.
    void setSettings(const Settings &s);
    static Settings sensorsOwn(const Settings &all);  // the rest at its defaults
    Settings settings();  // as sensorsOwn() has them
    // What the sensor has, in the sliders' terms: going over from automatic to manual with these values changes nothing.
    // exposure in lines; gain in gainOf's steps; lift: Processor::setLift, in whole percent.
    // reserve: how far the sensor's colour gains are turned down below red, green, blue (Settings::keepBright). total() makes up for it.
    // With Settings::hdr the frames take turns: kLong has all the light there is, kShort less: by less gain, by colour gains of 64, where
    // each colour ends at the most the sensor can say, and only then by a shorter exposure. exposure, gain and colours stay what the
    // picture as a whole is to look like. lines and own (gain) are what this frame got; light is how bright its green is against what was
    // asked for, and what its red and blue are to be multiplied by then.
    enum Turn { kNoTurn, kLong, kShort };
    static constexpr int kHdrLess = 4;  // how much darker the darker frame is without automatic exposure
    // Over 250 one frame in ten had its exposure written too late (measured 26 December). Whether they help in this light: AutoControl::helps.
    static bool takesTurns(const Settings &s, int fps) { return s.hdr && !s.lowLatency && fps <= 250; }
    struct Live { int exposure, gain, red, green, blue; float lift = 1, reserve = 1; int lines = 0, turn = kNoTurn; float light = 1, own = 1, redTimes = 1, blueTimes = 1; bool squeezed = false; float total() const { return lift * reserve; } float asked() const { return (float)(exposure * gainOf(gain)); } };
    // The sensor measures up to twice the light that is white at colour gain 128, and cuts off what is over that (measured 25 December).
    // So all three are turned down until green, half of the pixels, just reaches white. A red or blue whose register is under 64 ends
    // before white: from there it follows its green neighbours (followGreen), so what is blown out turns white and gets no fringe.
    static double reserveOf(int green);
    // Pixels from..to of a GRBG picture that hold (to: exclusive) as much red or blue as the sensor can say, given as raw codes; 256: no limit.
    static void followGreen(uint8_t *picture, int width, uint32_t from, uint32_t to, int mostRed, int mostBlue);
    Live live();  // of the frame lent out last (what is written shows a few frames later); without one, as written
    // Our own automatic exposure and white balance (see AutoControl): sensor values that the
    // control thread writes when the settings ask for them. lines: exposure in sensor lines;
    // gain: the 0x00 register; red, green, blue: the white balance gain registers. -1 keeps.
    // blue goes up to kMaxBlue: over 255 the sensor boosts blue before its converter (0x4D, kBlueBoost times, measured)
    // and the register holds the rest. In warm light that leaves red and green enough gain to reach white.
    static constexpr double kBlueBoost = 1.74, kMaxBlue = 255 * kBlueBoost;
    struct AutoValues { int lines = -1, gain = -1, red = -1, green = -1, blue = -1; float lift = 1; int less = kHdrLess; };  // less: how much darker the darker of two exposures is, 0: one is enough now, see Settings::hdr
    void setAuto(const AutoValues &v);
    int frameLines() const { return w_ == 320 ? 278 : 510; }  // lines per frame incl. blanking (measured)
    bool darkActive() const { return darkOn_ && darkLoaded_; }  // dark frames are being subtracted in this mode
    // The sensor's gamma curve undone (0-255 -> 0-256, Q6) and put back. Dark patterns only subtract right without it: the curve
    // makes them 3.5 times as strong in the dark and half as strong in bright parts. Full white stays above everything.
    static int16_t linear(uint8_t raw);
    static uint8_t encoded(int linearQ6);
    static double encodedAt(double linear);  // the same without rounding, 0-256 -> 0-255
    // The microphones' four data lines (0x22, bits 0-3) change all the time in a working camera, also when nobody records. Standing
    // still: the camera slept on USB with 0xE7 bit 1 on (see stop) and gives no sound until its chip restarts. About 10 ms.
    bool soundStuck();  // false also for a camera that does not answer
    void restartOnWake() { regWrite(0xe7, 0x3f); }  // the chip restarts after the next USB sleep, see driver/fix-mic.ps1. Then close it
    bool evens = true;    // the pixels evened out, when there is a calibration and dark frames are on; set before start()
    int darkCapture = 0;  // the sensor's black target (kBlackTarget: as for dark frame subtraction), without subtracting; set before start()
    // Set before start(640, ...): all the rows the sensor can send, for looking at its noise. The first kMaskedRows never see light; they
    // come out white until the sensor's black is held (holdBlack), about two seconds. Beside the picture it has no such pixels, and past
    // 640 a row the sensor puts numbers of its own among them.
    bool whole = false;
    static constexpr int kWholeH = 496, kMaskedRows = 8;
    // The highest gain step the sensor is set to. At the fast rates' current its black correction runs out over about 12x and dark parts
    // are cut off (measured 26 December); from 8x up the picture is lifted instead, which has no more noise.
    static constexpr int kMostStep = 79, kFastMostStep = 48;
    int mostStep() const { return wide_ ? kFastMostStep : kMostStep; }  // of the mode start() was given
    static constexpr int kBlackTarget = 0x88, kBlackCapture = 0x98;  // capture: high enough that no noise is cut off at 0
    // The fast rates' pattern is seven times as strong and their black lower: at 8x one dark sample in ten was cut off at 0, and the dark frames no longer fitted
    // what was left (1 January 2027: 0.7 to 1.2 codes wrong, lifted eightfold; with this target nothing to be seen). It costs the brightest 6 %.
    // shortcut: the other rates by hand at more than 4x cut off noise as well, raise it there too if somebody uses that.
    static constexpr int kFastBlackTarget = 0x90, kBlackRaise = 998;  // and how much higher black is with it (Q6, white balance even)
    int blackRaise() const { return wide_ ? kBlackRaise : 0; }  // of the mode start() was given; dark files have black without it

private:
    void regWrite(uint16_t reg, uint8_t val);
    uint8_t regRead(uint16_t reg);
    bool sccbStatus();
    void sccbWrite(uint8_t reg, uint8_t val);
    uint8_t sccbRead(uint8_t reg);
    void regArray(const uint8_t (*d)[2], int n);
    void sccbArray(const uint8_t (*d)[2], int n);
    void setLed(bool on);
    void apply(const Settings &s, const Settings *old);
    void writeWb(int red, int green, int blue);
    bool boostFor(int blue) const { return blue > 255 || (blueBoost_ && blue > 230); }  // no switching back and forth around 255
    void setLiveManual(const Settings &s);  // with setLock_ held
    // Two exposures in turn. An exposure is written while a frame is read out and shows two frames later, gains one frame later, so each
    // frame needs its own writes in time: a thread does nothing else, and while it runs only it writes them.
    static constexpr int kGainTurns = 190;  // fps up to which gains can take turns too: at 250 half of the frames came out black (measured 28 December)
    struct Plan { bool on = false, byGain = false, colours = false; int step = 0, shortStep = 0, shortLines = 0, lines = 0, asked = 0, less = 0; };  // the last three: what it was made for
    Plan plan(const Settings &s, int lines, int step, int less = kHdrLess) const;  // for a picture as with these lines at this gain step
    void startTurns(const Plan &p, int lines, int step);  // the lines and gain step the sensor has
    void planAgain();                         // black has become known, or is about to be learnt; or colours_ changed
    // The colour gains take turns too, until frames get lost: with two cameras at 120 fps, 1.3 % came in damaged without any writes, 2 % with
    // the gain's, 6 % with these as well (measured 28 December). From start() on.
    std::atomic<bool> colours_{false};
    Plan plan_;                               // the control thread's, and start()'s
    uint64_t stopTurns();                     // the frame from which on another exposure can be written
    void turnLoop();
    std::atomic<bool> turnsOn_{false};
    struct {
        bool ending = false;
        int shortLines = 0, step[2] = {};
        uint32_t wb[2] = {};  // the colour gains, as in liveKey_; [1]: 0 for the same
        uint64_t last = 0;
        struct { uint64_t from; int lines; float between; } sent[16] = {};  // between: the light (lines x gain) that tells the two kinds apart
        struct { uint64_t from; int step; uint32_t wb; } gains[16] = {};
        int n = 0, m = 0;
        struct { int step; uint32_t wb; } due[2] = {};  // the gains that go with the lines last written for a long and a short one
    } turns_;  // under shownLock_
    static constexpr uint32_t kWbBits = 0xFFFFFF00, kWbDark = 64u << 8 | 64u << 16 | 64u << 24;
    void writeGain(int step);
    std::thread turnThread_;
    void readLoop();
    void controlLoop();
    void stepAside();                  // moves the frames a little in time; compressed ones also get smaller
    std::atomic<bool> crowded_{false};  // two frames broke close together: the reader asks for that
    uint64_t lastBroke_ = 0;            // the reader's: the last broken frame, 0: none
    uint64_t midFrame(uint64_t id);
    void frameEnd();  // waits for the next whole frame
    // The sensor's black level, held still (see blackDue).
    static constexpr int kBlackFrames = 64;
    struct BlackMean { uint8_t seen[4][kBlackFrames]; int n, odd; uint64_t at; } black_[256] = {};  // by gain step | blue boost << 7
    static constexpr int kBlackLife = 1800000, kBlackAuto = -1, kBlackLoose = -2;  // ms; loose: held as it was when the gain changed
    uint8_t longer_ = 0;                     // this mode's Rate::longer
    std::atomic<int> heldBlack_{kBlackAuto};  // whose offsets the sensor holds
    int learning_ = kBlackAuto;               // whose offsets are being averaged
    bool blackDue() const;
    void holdBlack(int key);
    void gainSettled();
    template <class F> uint64_t inPicture(uint64_t id, F what);
    void freeBlack();
    void scan(const uint8_t *data, int len, int64_t qpc);
    void add(int type, const uint8_t *data, int len, int64_t qpc);

    std::wstring id_, camera_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE usb_ = nullptr;
    UCHAR bulkEp_ = 0;
    int w_ = 640, h_ = 480, fps_ = 0, asked_ = 640;
    bool narrow_ = false;
    std::atomic<bool> squeezed_{false}, restart_{false};  // restart_: Settings::compress changed; the reader ends, and every program opens the camera anew
    bool wantsSqueezed(const Settings &s) const { return (s.compress || (w_ == 640 && fps_ == kSqueezedOnly && asked_ != kNarrow)) && !whole && !darkCapture && evens; }
    JpegIn jpeg_;
    int jpegRows_ = 0;
    uint8_t coarse_ = 4;     // what 0x4E is while the camera compresses
    std::vector<uint8_t> jpegOut_;
    uint8_t part_[kNarrow];  // of a narrow row, until the rest of it comes
    int parts_ = 0;
    std::vector<uint8_t> wide640_;
    ULONGLONG began_ = 0;  // when streaming started
    DWORD deadBy_ = 0;     // Windows error; WAIT_TIMEOUT: silent, ERROR_INVALID_DATA: no whole picture

    std::recursive_mutex usbLock_;  // one register sequence at a time
    std::thread reader_, control_;
    std::atomic<bool> quit_{false}, quitControl_{false}, dead_{false}, streaming_{false};

    // Controls: wanted_ is set by callers; applied_ is what the sensor has (control thread).
    std::mutex setLock_;
    std::condition_variable setCv_;
    Settings wanted_, applied_;
    bool dirty_ = false, fresh_ = false;  // fresh_: the sensor was (re)initialised, write everything
    AutoValues auto_;                     // wanted by AutoControl, not yet written
    bool autoDirty_ = false;
    Live live_ = {};
    void publishLive(uint64_t from, bool turned = false);  // live_ and liveKey_, from that frame on; turned: as turns_ says, also after they ended; with setLock_ held
    struct Shown { uint64_t from; Live live; uint64_t key; bool turns; };
    Shown shownAt(uint64_t id);
    std::mutex shownLock_;
    std::vector<Shown> shown_;  // the last few changes, oldest first; under shownLock_
    uint64_t lastFrame();       // readyId_
    void setLiveWb(int red, int green, int blue);  // blue: up to kMaxBlue; with setLock_ held
    bool keepBright_ = false;  // under usbLock_ or setLock_: apply() sets it with neither streaming change nor auto values under way
    bool blueBoost_ = false;  // control thread and start()
    uint32_t wbKey_ = 0;      // liveKey_'s white balance part

    // Dark frames for the streaming mode, and per-pixel offsets for the gain and white balance in use: built by the
    // reader thread when a frame starts with other values than last time, subtracted as the frame's bytes arrive.
    DarkMaps dark_;
    DarkMaps flat_;  // without dark frames: the black level alone; its pattern is empty
    bool usual_ = false;  // dark_ is the pattern every PS3 Eye has (dark-default.h)
    int mostRed_ = 256, mostBlue_ = 256;  // followGreen's, of this frame
    uint32_t followed_ = 0;               // up to here
    std::vector<uint32_t> hot_;           // pixels so hot that the dark frame says nothing about them, and the next one to fill
    size_t hotAt_ = 0;
    bool darkLoaded_ = false, darkUse_ = false;
    struct DarkOff { std::vector<int16_t> off; uint64_t key = ~0ull; bool maps = false; float squeeze = 0; EvenPixels even; } darkOff_[2];  // Q6, see darkOffsetsFor; maps: of dark_, not flat_
    std::vector<int8_t> pixelsBy_;  // see spreadPixels; empty: no calibration
    bool evenUse_ = false;                   // for this frame
    int darkNow_ = 0;  // two exposures in turn each have theirs
    std::atomic<bool> darkOn_{false};
    std::atomic<uint64_t> keyFrom_{0};  // the first picture with its gain
    std::atomic<uint64_t> liveKey_{0};  // darkOffsetsFor's key, as the sensor has them
    int liveLines_ = 0, liveStep_ = 0;  // exposure, and the sensor's gain (with two exposures not live_.gain); with setLock_ held
    bool wide_ = false;                 // the bridge takes the pixels in two at a time

    // Frames: three buffers, never reallocated. The reader fills buf_[building_]; a finished
    // frame becomes ready_; the consumer holds held_ (possibly while it is still building).
    // Hand-overs are index swaps. Frame ids count up from each frame start.
    std::vector<uint8_t> buf_[3];
    int building_ = 0, ready_ = -1, held_ = -1;
    uint64_t buildId_ = 0, takenId_ = 0, begunId_ = 0;
    std::atomic<uint64_t> readyId_{0};  // written with frameLock_ held; readLoop looks without
    BothKinds kinds_;  // with frameLock_ held
    uint64_t doubtful_ = 0;  // a frame whose exposure was written too close to its start to know if it got it: not shown, or it could flash
    bool suits(uint64_t id) const { return !turnsOn_ || (kinds_.suits(id) && id != doubtful_); }
    void taken(uint64_t id) { kinds_.taken(id), begunId_ = id; }
    int buildRows_ = -1;  // complete rows of the building frame, -1 when dropped
    int64_t readyQpc_ = 0;
    std::mutex frameLock_;
    std::condition_variable frameCv_;
    uint32_t len_ = 0, lastPts_ = 0;
    int lastFid_ = 0, lastType_ = 0;
    std::vector<uint8_t> xfer_;  // bulk transfer buffers, allocated once
};

} // namespace ps3eye
