// See ps3eye.h. Register tables, rate tables and packet parsing are taken from
// PS3EYEDriver (which took them from Linux gspca ov534.c); the USB layer is new (WinUSB).
#include "ps3eye.h"
#include "dark-default.h"
#include <setupapi.h>
#include <avrt.h>
#include <algorithm>
#include <array>
#include <numeric>
#include <emmintrin.h>

namespace ps3eye {

// Interface GUID that CL-Eye's PS3EyeCamera.inf (WinUSB) registers for the camera function.

enum { REG_ADDRESS = 0xf1, REG_SUBADDR, REG_WRITE, REG_READ, REG_OPERATION, REG_STATUS };
enum { OP_WRITE_3 = 0x37, OP_WRITE_2 = 0x33, OP_READ_2 = 0xf9 };
enum { DISCARD, FIRST, INTER, LAST };
// Bytes per packet. Bigger ones make the rows flicker less; from 5 KB on frames break. The fixed row
// pattern goes with it: another size needs new dark frames (kDarkName) and dark-default.h.
enum { PAYLOAD = 4096 };

#define N(a) int(sizeof(a) / sizeof((a)[0]))

static const uint8_t ov534_init[][2] = {
    {0xe7, 0x28}, {REG_ADDRESS, 0x42},  // 0xE7 bits 1 and 4 stay off, unlike the usual tables: see open and stop
    {0x92, 0x01}, {0x93, 0x18}, {0x94, 0x10}, {0x95, 0x10}, {0xE2, 0x00}, {0xE7, 0x2C},
    {0x96, 0x00}, {0x97, 0x20}, {0x97, 0x20}, {0x97, 0x20}, {0x97, 0x0A}, {0x97, 0x3F},
    {0x97, 0x4A}, {0x97, 0x20}, {0x97, 0x15}, {0x97, 0x0B},
    {0x8E, 0x40}, {0x1F, 0x81}, {0xC0, 0x50}, {0xC1, 0x3C}, {0xC2, 0x01}, {0xC3, 0x01},
    {0x50, 0x89}, {0x88, 0x08}, {0x8D, 0x00}, {0x8E, 0x00},
    {0x1C, 0x00},                              // video data start (V_FMT)
    {0x1D, 0x00},                              // RAW8 mode
    {0x1D, PAYLOAD >> 10}, {0x1D, 0x00},       // payload size, in units of 4 bytes
    {0x1D, 0x01}, {0x1D, 0x2C}, {0x1D, 0x00},  // frame size 0x012C00 * 4 = 640 * 480
    {0x1C, 0x0A}, {0x1D, 0x08}, {0x1D, 0x0E},  // turn on UVC header
    {0x34, 0x05}, {0xE3, 0x04}, {0x89, 0x00}, {0x76, 0x00}, {0xE7, 0x2C}, {0x31, 0xF9},
    {0x25, 0x42}, {0x21, 0xF0}, {0xE5, 0x04},
};
static const uint8_t ov772x_init[][2] = {
    {0x12, 0x80}, {0x3D, 0x00},
    {0x12, 0x01},  // processed Bayer RAW (8 bit)
    {0x11, 0x01}, {0x14, 0x40}, {0x15, 0x00}, {0x63, 0xAA}, {0x64, 0x87}, {0x66, 0x00},
    {0x67, 0x02}, {0x17, 0x26}, {0x18, 0xA0}, {0x19, 0x07}, {0x1A, 0xF0}, {0x29, 0xA0},
    {0x2A, 0x00}, {0x2C, 0xF0}, {0x20, 0x10}, {0x4E, 0x0F}, {0x3E, 0xF3}, {0x0D, 0x41},
    {0x32, 0x00}, {0x13, 0xF0}, {0x22, 0x7F}, {0x23, 0x03}, {0x24, 0x40}, {0x25, 0x30},
    {0x26, 0xA1}, {0x2A, 0x00}, {0x2B, 0x00}, {0x13, 0xF7}, {0x0C, 0xC0},
    {0x11, 0x00}, {0x0D, 0x41}, {0x8E, 0x00},
};
static const uint8_t bridge_vga[][2] = {{0x1c, 0x00}, {0x1d, 0x00}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00}, {0x1d, 0x01},
                                        {0x1d, 0x2C}, {0x1d, 0x00}, {0xc0, 0x50}, {0xc1, 0x3c}};
static const uint8_t sensor_vga[][2] = {{0x12, 0x01}, {0x17, 0x26}, {0x18, 0xa0}, {0x19, 0x07},
                                        {0x1a, 0xf0}, {0x29, 0xa0}, {0x2c, 0xf0}, {0x65, 0x20}};
static const uint8_t bridge_qvga[][2] = {{0x1c, 0x00}, {0x1d, 0x00}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00}, {0x1d, 0x00},
                                         {0x1d, 0x4b}, {0x1d, 0x00}, {0xc0, 0x28}, {0xc1, 0x1e}};
static const uint8_t sensor_qvga[][2] = {{0x12, 0x41}, {0x17, 0x3f}, {0x18, 0x50}, {0x19, 0x03},
                                         {0x1a, 0x78}, {0x29, 0x50}, {0x2c, 0x78}, {0x65, 0x2f}};

// Faster than this the bridge drops pixels within the rows. Taken in as 16-bit pixels, half as many a row, the same bytes
// arrive whole (measured 23 December, up to 120 and 300 fps). bridge_narrow goes back.
static const uint8_t bridge_vga_wide[][2] = {{0x88, 0x00}, {0x1c, 0x00}, {0x1d, 0x40}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00}, {0x1d, 0x01}, {0x1d, 0x2c}, {0x1d, 0x00},
                                             {0x8d, 0x1c}, {0x8e, 0x80}, {0xc0, 0x28}, {0xc1, 0x3c}, {0xc2, 0x0c}, {0xc3, 0x69}};
static const uint8_t bridge_qvga_wide[][2] = {{0x88, 0x00}, {0x1c, 0x00}, {0x1d, 0x40}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00}, {0x1d, 0x00}, {0x1d, 0x4b}, {0x1d, 0x00},
                                              {0x8d, 0x1c}, {0x8e, 0x80}, {0xc0, 0x14}, {0xc1, 0x1e}, {0xc2, 0x0c}, {0xc3, 0x69}};
static const uint8_t bridge_narrow[][2] = {{0x88, 0x08}, {0x8d, 0x00}, {0x8e, 0x00}, {0xc2, 0x01}, {0xc3, 0x01}};
static const uint8_t bridge_2k[][2] = {{0x1c, 0x00}, {0x1d, 0x00}, {0x1d, 0x02}, {0x1d, 0x00}};

// JPEG (Camera::squeezed), over the tables above: pixels in two at a time as in the wide ones. Blocks of 512 bytes: after a file that filled
// its last block to the brim, the camera leaves out the start of the next one with every bigger size (1 to 4 KB; 25 lost of 480 in a still
// picture that stayed at that size), and none was lost in 22 such files with this. 0x35 stays on through a reset of the bridge.
enum { SQUEEZED = 512 };
// 0x4E: how coarse, 1/16 of the standard's tables (found 1 January 2027); the chip starts with 4, and the file's head says what was used.
static const uint8_t bridge_plain[][2] = {{0x35, 0x00}, {0xd9, 0x21}, {0xda, 0x00}, {0x4e, 0x04}};

// Sensor reference current (0x4F, high half; the chip starts with 1). With that its converter can't settle in time at the fast clocks,
// which showed as grain: 9.5 codes at 112 fps against 0.8 with 15 (measured 26 December). The slower clocks don't need it.
static const uint8_t kUsualCurrent = 0x10, kFastCurrent = 0xF0;

struct Rate { uint16_t fps; uint8_t r11, r0d, re5; bool wide; uint8_t longer = 0; };  // longer: clocks added to a row's 784
// The PLL (r0d bits 7:6: 1, 4, 6, 8x) sets the dark stripes: 4x gives the fewest where it reaches the rate (measured).
// Dark frames belong to a clock: change kDarkName in settings.cpp with any clock below.
// 40 at 640 x 480 is 50's with longer rows, and has its dark frames: a clock of its own gave yellow and blue rings around a lamp, as the
// colours of the longer of two exposures were up to 10 % off (measured 30 December).
// With 0x02 in 0xe5 the PLL can't give 8x: 137 and 17 fps were made with that, and it ran free at 6.8x (30 December).
// The fast ones (wide) also need more reference current in the sensor (kFastCurrent). 150 at 640 x 480 only arrives as JPEG: its rows come
// faster than USB takes them. 135 is its clock with longer rows; 137.4 is the last that arrives, on both cameras (31 December).
static const Rate rate_vga[] = {
    {Camera::kSqueezedOnly, 0x00, 0x41, 0x01, true},
    {135, 0x00, 0x41, 0x01, true, 87},
    {120, 0x00, 0xc1, 0x04, true}, {100, 0x00, 0x41, 0x02, true}, {90, 0x00, 0x81, 0x04, true}, {75, 0x00, 0x41, 0x03}, {60, 0x00, 0x41, 0x04}, {50, 0x01, 0x41, 0x02}, {40, 0x01, 0x41, 0x02, false, 196},
    {33, 0x02, 0x41, 0x02}, {30, 0x01, 0x41, 0x04}, {25, 0x00, 0x01, 0x02}, {20, 0x04, 0x41, 0x02}, {15, 0x09, 0x81, 0x02},
    {10, 0x09, 0x41, 0x02}, {8, 0x02, 0x01, 0x02}, {5, 0x04, 0x01, 0x02}, {3, 0x06, 0x01, 0x02},
    {2, 0x09, 0x01, 0x02}};
static const Rate rate_narrow[] = {{150, 0x00, 0x41, 0x01, true}};
static const Rate rate_qvga[] = {
    {375, 0x00, 0x41, 0x01, true}, {300, 0x00, 0xc1, 0x04, true}, {250, 0x00, 0x41, 0x02, true}, {225, 0x00, 0x81, 0x04, true}, {187, 0x00, 0x41, 0x03}, {150, 0x00, 0x41, 0x04}, {140, 0x01, 0x81, 0x03}, {125, 0x01, 0x41, 0x02},
    {100, 0x02, 0xc1, 0x04}, {93, 0x03, 0x81, 0x02}, {75, 0x04, 0x81, 0x02}, {60, 0x04, 0xc1, 0x04},
    {50, 0x04, 0x41, 0x02}, {40, 0x06, 0x81, 0x03}, {37, 0x00, 0x01, 0x04}, {30, 0x04, 0x41, 0x04},
    {17, 0x0a, 0x41, 0x03}, {15, 0x18, 0x81, 0x02}, {12, 0x02, 0x01, 0x04}, {10, 0x18, 0x41, 0x02},
    {7, 0x04, 0x01, 0x04}, {5, 0x06, 0x01, 0x04}, {3, 0x09, 0x01, 0x04}, {2, 0x18, 0x01, 0x02}};

static const Rate &findRate(int width, int fps) {
    if (width == Camera::kNarrow) return rate_narrow[0];
    const Rate *r = width == 640 ? rate_vga : rate_qvga;
    int n = width == 640 ? N(rate_vga) : N(rate_qvga);
    for (int i = 0; i < n - 1; i++)
        if (fps * 100 >= r[i].fps * 96) return r[i];  // 4 % less is still that one: 90 at 320 x 240 is 93
    return r[n - 1];
}
int Camera::rateFor(int width, int fps) { return findRate(width, fps).fps; }
double Camera::exactRate(int width, int fps) {
    static const int pll[] = {1, 4, 6, 8};
    const Rate &r = findRate(width, fps);
    return (width == 320 ? 187.5 : 75.0) * pll[r.r0d >> 6] / ((r.r11 + 1) * (r.re5 + 1)) * 784 / (784 + r.longer);
}
std::vector<int> Camera::rates(int width) {
    std::vector<int> v;
    if (width == kNarrow) for (const Rate &r : rate_narrow) v.push_back(r.fps);
    else if (width == 640) for (const Rate &r : rate_vga) v.push_back(r.fps);
    else for (const Rate &r : rate_qvga) v.push_back(r.fps);
    return v;
}

static const int kMaxFrame = 640 * Camera::kWholeH;

// What the camera's encoder makes of a number on average, with noise on it: it rounds towards 0 (see jpegin.h), so small ones vanish unless the noise
// carries them over. All in its steps: the number up to 16 by sixteenths, the noise up to 4 by eighths. Beyond those nothing is lost.
struct Squeezed {
    float of[33][257];
    Squeezed() {
        for (int n = 0; n < 33; n++) for (int i = 0; i < 257; i++) {
            const double noise = (std::max)(n / 8.0, 0.02), at = i / 16.0;
            double sum = 0;
            for (int k = 1; k < at + 4 * noise + 1; k++) sum += (k == 1 ? 1.47 : 1) * 0.5 * (erf((at - k) / noise * 0.70710678) + erf((at + k) / noise * 0.70710678));
            of[n][i] = (float)sum;
        }
    }
};
static const Squeezed &squeezeTable() { static const Squeezed s; return s; }

// The sensor's gamma curve is on in raw mode, at its power-up values (datasheet registers 0x7E-0x8D). Checked with the lens
// covered: undone here, noise and pattern match the same recordings with the curve off within 1 % (gain 16 and 63).
static const int kGammaIn[] = {0, 4, 8, 16, 32, 40, 48, 56, 64, 72, 80, 96, 112, 144, 176, 208, 256};
static const int kGammaOut[] = {0, 14, 26, 49, 90, 105, 117, 126, 136, 143, 150, 163, 175, 196, 215, 232, 256};
struct GammaTables {
    int16_t lin[256];
    uint8_t enc[4096];  // by Q4
    GammaTables() {
        const int *in = kGammaIn, *out = kGammaOut;
        for (int i = 0, k = 0; i < 256; i++) {
            while (i >= out[k + 1]) k++;
            lin[i] = (int16_t)lround((in[k] + (double)(i - out[k]) * (in[k + 1] - in[k]) / (out[k + 1] - out[k])) * 64);
        }
        lin[255] = INT16_MAX;  // clipped: stays white whatever is taken away
        for (int i = 0, k = 0; i < 4096; i++) {
            const double v = (i + 0.5) / 16;
            while (v >= in[k + 1]) k++;
            const long e = lround(out[k] + (v - in[k]) * (out[k + 1] - out[k]) / (in[k + 1] - in[k]));
            enc[i] = (uint8_t)(e > 255 ? 255 : e);
        }
    }
};
static const GammaTables gammaTables;
int16_t Camera::linear(uint8_t raw) { return gammaTables.lin[raw]; }
double Camera::encodedAt(double v) {
    int k = 0;
    while (k < N(kGammaIn) - 2 && v >= kGammaIn[k + 1]) k++;
    const double e = kGammaOut[k] + (v - kGammaIn[k]) * (kGammaOut[k + 1] - kGammaOut[k]) / (kGammaIn[k + 1] - kGammaIn[k]);
    return e < 0 ? 0 : e > 255 ? 255 : e;
}
uint8_t Camera::encoded(int v) { return gammaTables.enc[(v < 0 ? 0 : v > 16383 ? 16383 : v) >> 2]; }

// The sensor's black level target (0x42-0x45; its own value is 0x80), raised while dark frames are used: at 0x80 half the dark
// pixels are cut off at 0 at gain 63, so the maps miss part of the pattern and dark noise averages too bright. Costs about 6 %
// of the range in highlights.
// 512 KB queued (about 22 ms of video at 75 fps), in small steps so rows reach the consumer early.
static const int kQueued = 512 * 1024;
int Camera::transferBytes = 16384;
std::vector<Camera::TestReg> Camera::testRegs;

bool Camera::open(const std::wstring &path) {
    close();
    id_ = cameraId(path), camera_.clear();
    const ULONGLONG asked = GetTickCount64();
    if (!openUsb(path, file_, usb_, 100)) {  // the microphone's light has the camera for a moment each second
        const DWORD error = GetLastError();
        if (error != ERROR_ACCESS_DENIED) sleepDiary(id_, L"did not open: Windows error " + std::to_wstring(error));
        SetLastError(error);
        return false;
    }
    if (const ULONGLONG took = GetTickCount64() - asked; took > 1000) sleepDiary(id_, L"took " + std::to_wstring(took) + L" ms to open");

    USB_INTERFACE_DESCRIPTOR id;
    WINUSB_PIPE_INFORMATION pipe;
    if (WinUsb_QueryInterfaceSettings(usb_, 0, &id))
        for (UCHAR i = 0; i < id.bNumEndpoints; i++)
            if (WinUsb_QueryPipe(usb_, 0, i, &pipe) && pipe.PipeType == UsbdPipeTypeBulk &&
                USB_ENDPOINT_DIRECTION_IN(pipe.PipeId) && pipe.MaximumPacketSize) { bulkEp_ = pipe.PipeId; break; }
    if (!bulkEp_) { close(); return false; }
    UCHAR raw = TRUE;  // RAW_IO: requests go straight to the host controller; ignored if refused
    WinUsb_SetPipePolicy(usb_, bulkEp_, RAW_IO, sizeof raw, &raw);
    // One that hangs would take half a second for each of the hundreds of registers below.
    if (uint8_t v; !bridgeAnswers(usb_, 0xe7, v) && !bridgeAnswers(usb_, 0xe7, v)) {
        sleepDiary(id_, L"does not answer: Windows error " + std::to_wstring(GetLastError()));
        close();
        return false;
    }

    {
        std::lock_guard<std::recursive_mutex> lk(usbLock_);
        // Usually 0x3a, but bit 4 makes the chip restart when USB wakes it: a program that ended right here left a camera that came
        // back from its sleep as a new one, now and then without its microphone (measured 28 December).
        regWrite(0xe7, 0x28);  // reset bridge
        regWrite(0xe0, 0x08);
        Sleep(100);
        regWrite(REG_ADDRESS, 0x42);  // sensor address
        sccbWrite(0x12, 0x80);        // reset sensor
        Sleep(10);
        sccbRead(0x0a); sccbRead(0x0a); sccbRead(0x0b); sccbRead(0x0b);  // probe, as the original does
        regArray(ov534_init, N(ov534_init));
        regArray(bridge_plain, N(bridge_plain));  // a program that ended in the middle may have left it on
        setLed(true);
        sccbArray(ov772x_init, N(ov772x_init));
        regWrite(0xe0, 0x09);
        setLed(false);
    }
    {
        std::lock_guard<std::mutex> lk(setLock_);
        fresh_ = dirty_ = true;
    }
    quitControl_ = false;
    control_ = std::thread(&Camera::controlLoop, this), turnThread_ = std::thread(&Camera::turnLoop, this);
    return true;
}

void Camera::close() {
    stop();
    if (control_.joinable()) {
        { std::lock_guard<std::mutex> lk(setLock_); quitControl_ = true; }
        setCv_.notify_all();
        control_.join(), turnThread_.join();
    }
    closeUsb(file_, usb_);
    bulkEp_ = 0;
}

static int stepFrom(int reg);
bool Camera::start(int width, int fps) {
    if (!usb_) return false;
    if (camera_.empty()) recognise();
    stop();
    if (xfer_.empty()) {  // here, as many a program makes a camera only to ask what it can do. Touched once, so streaming causes no page faults
        for (auto &b : buf_) b.assign(kMaxFrame, 0);
        darkOff_[0].off.assign(kMaxFrame, 0), darkOff_[1].off.assign(kMaxFrame, 0);
        xfer_.assign(kQueued, 0);
    }
    w_ = width == 320 ? 320 : 640;
    h_ = w_ * 3 / 4;
    asked_ = width, parts_ = 0;
    fps_ = findRate(width == kNarrow && !whole ? kNarrow : w_, fps).fps;
    restart_ = false;
    squeezed_ = wantsSqueezed(settings());
    narrow_ = width == kNarrow && !whole && !squeezed_;  // compressed, the whole width arrives as fast, and the program gets the same part of it
    if (w_ == 640 && fps_ == kSqueezedOnly && !narrow_ && !squeezed_) fps = 135;
    {
        std::lock_guard<std::recursive_mutex> lk(usbLock_);
        regWrite(0xe7, regRead(0xe7) & ~0x01);  // wake the sensor (see stop); it keeps its registers and needs no pause
        const Rate &r = findRate(narrow_ ? kNarrow : w_, fps);
        if (w_ == 320) sccbArray(sensor_qvga, N(sensor_qvga));
        else sccbArray(sensor_vga, N(sensor_vga));
        if (r.wide && w_ == 320) regArray(bridge_qvga_wide, N(bridge_qvga_wide));
        else if (r.wide) regArray(bridge_vga_wide, N(bridge_vga_wide));
        else if (w_ == 320) regArray(bridge_qvga, N(bridge_qvga));
        else regArray(bridge_vga, N(bridge_vga));
        if (whole && w_ == 640) {
            h_ = kWholeH;
            const uint8_t bridge[][2] = {{0x1c, 0x00}, {0x1d, (uint8_t)(r.wide ? 0x40 : 0)}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00},
                                         {0x1d, 0x01}, {0x1d, 0x36}, {0x1d, 0x00}, {0xc1, kWholeH / 8}};  // 0x013600 * 4 = 640 * 496
            const uint8_t sensor[][2] = {{0x19, 0x00}, {0x1a, kWholeH / 2}, {0x2c, kWholeH / 2}};
            regArray(bridge, N(bridge)), sccbArray(sensor, N(sensor));
        }
        if (narrow_) {
            const uint8_t bridge[][2] = {{0x1c, 0x00}, {0x1d, 0x40}, {0x1d, PAYLOAD >> 10}, {0x1d, 0x00},
                                         {0x1d, 0x01}, {0x1d, 0x0e}, {0x1d, 0x00}, {0xc0, kNarrow / 16}};  // 0x010e00 * 4 = 576 * 480
            const uint8_t sensor[][2] = {{0x17, 0x26 + (640 - kNarrow) / 8}, {0x18, kNarrow / 4}, {0x29, kNarrow / 4}};
            regArray(bridge, N(bridge)), sccbArray(sensor, N(sensor));
        }
        if (squeezed_) {
            const int quarter = w_ * h_ / 4;
            coarse_ = settings().compress ? 2 : 1, squeezeTable();  // made now, not while a frame comes
            const uint8_t bridge[][2] = {{0x88, 0x00}, {0x8d, 0x1c}, {0x8e, 0x80}, {0xc0, (uint8_t)(w_ / 16)}, {0xc1, (uint8_t)(h_ / 8)}, {0xc2, 0x0c}, {0xc3, 0x69},
                                         {0x35, 0x02}, {0xd9, 0x10}, {0x4e, coarse_}, {0x1c, 0x00}, {0x1d, 0x40}, {0x1d, SQUEEZED >> 10}, {0x1d, SQUEEZED >> 2 & 255},
                                         {0x1d, (uint8_t)(quarter >> 16)}, {0x1d, (uint8_t)(quarter >> 8)}, {0x1d, (uint8_t)quarter}, {0x1c, 0x0a}, {0x1d, 0x08}, {0x1d, 0x0e}};
            regArray(bridge, N(bridge));
            jpegOut_.assign((size_t)w_ * h_, 0), jpegRows_ = 0;
        } else regArray(bridge_plain, N(bridge_plain));
        wide_ = r.wide;
        sccbWrite(0x11, r.r11);
        sccbWrite(0x0d, r.r0d);
        sccbWrite(0x2b, longer_ = r.longer);
        sccbWrite(0x4f, r.wide ? kFastCurrent : kUsualCurrent);
        regWrite(0xe5, r.re5);
        fps_ = r.fps;
        darkLoaded_ = loadDark(camera_, w_, fps_, dark_), darkOff_[0].key = darkOff_[1].key = ~0ull;
        hot_ = darkLoaded_ ? hotPixels(dark_) : std::vector<uint32_t>();
        flat_.w = w_, flat_.h = h_, flat_.lines = 0;
        for (int c = 0; c < 4; c++) flat_.black[0][c] = kFlatBlack, flat_.black[1][c] = flatBlackHigh(w_, fps_);
        if (std::vector<int8_t> map; evens && !whole && loadPixels(camera_, map)) spreadPixels(map, w_, pixelsBy_);
        else pixelsBy_.clear();
        usual_ = !darkLoaded_ && (dark_ = flat_, dark_.fps = fps_, usualRows(dark_));
        for (DarkMaps *m : {&dark_, &flat_}) for (auto &gain : m->black) for (int16_t &black : gain) black = (int16_t)(black + blackRaise());
        sccbWrite(0x0c, sccbRead(0x0c) | 0xc0);  // COM3 mirror+flip: upright as the PS3 Eye is mounted
        Settings s = settings();
        turnsOn_ = false, colours_ = fps_ <= kGainTurns;
        apply(s, nullptr);  // everything, before the first frame
        {
            std::lock_guard<std::mutex> l2(setLock_);
            applied_ = s, fresh_ = false;
            setLiveManual(s);
            { std::lock_guard<std::mutex> l(shownLock_); shown_.clear(); }
            // What automatic asks for already, as from when the camera was last used: from the first frame on, or it would judge by wrong ones.
            const AutoValues v = auto_;
            const bool ae = s.autoExposure && v.lines >= 0 && v.gain >= 0, wb = s.whiteBalance != kWbManual && v.red >= 0;
            if (wb) writeWb(v.red, v.green, v.blue), setLiveWb(v.red, v.green, v.blue);
            if (ae) {
                const int step = stepFrom(v.gain);
                const Plan p = plan(s, v.lines, step, v.less);
                const int lines = p.on ? frameLines() - 2 : v.lines;
                sccbWrite(0x08, (uint8_t)(lines >> 8)), sccbWrite(0x10, (uint8_t)lines);
                liveStep_ = p.on ? p.step : step, writeGain(liveStep_);
                live_.exposure = liveLines_ = v.lines, live_.gain = step, live_.lift = v.lift;
                if (p.on) startTurns(p, lines, p.step);
            }
            if (const Plan p = plan(s, s.exposure, s.gain); !s.autoExposure && p.on) startTurns(p, frameLines() - 2, p.step);
            publishLive(0);
            autoDirty_ = false;
        }
        setLed(true);
        for (const TestReg &t : testRegs) {
            const uint8_t v = t.mask == 0xFF ? t.val : (uint8_t)(((t.bridge ? regRead(t.reg) : sccbRead(t.reg)) & ~t.mask) | (t.val & t.mask));
            if (t.bridge) regWrite(t.reg, v);
            else sccbWrite(t.reg, v);
        }
        regWrite(0xe0, 0x00);  // start stream
    }
    {
        std::lock_guard<std::mutex> lk(frameLock_);
        building_ = 0, ready_ = held_ = -1;
        buildId_ = readyId_ = doubtful_ = 0;
        // The first picture after waking up is often black; at 320 x 240 with any gain the third is too dark too, up to by half.
        takenId_ = begunId_ = w_ == 320 && fps_ >= 15 ? 3 : fps_ >= 25;
        buildRows_ = -1;
    }
    len_ = lastPts_ = 0;
    lastBroke_ = 0, crowded_ = false;
    lastFid_ = 0;
    lastType_ = DISCARD;
    dead_ = false;
    quit_ = false;
    began_ = GetTickCount64();
    WinUsb_ResetPipe(usb_, bulkEp_);  // libusb_clear_halt in the original
    reader_ = std::thread(&Camera::readLoop, this);
    { std::lock_guard<std::mutex> lk(setLock_); streaming_ = true; if (wantsSqueezed(wanted_) != squeezed_) restart_ = true; }
    // Clocks of the crystal: 1500 a sample of the microphone, and a frame has 784 x 510 at 60 fps and 576 x 278 at 150.
    tellVideo(camera_, (w_ == 320 ? 576 * 278 / 1500.0 * 150 : 784 * 510 / 1500.0 * 60) / exactRate(narrow_ ? kNarrow : w_, fps_));
    setCv_.notify_all();  // turnLoop, or the first half a second has one exposure only
    return true;
}

void Camera::recognise() {
    bool sure;
    const std::wstring last = camera_ = cameraOn(id_, &sure);  // not empty: start() below doesn't come back here
    if (sure || !usb_) return;
    const Settings keep = settings();
    const int keepDark = darkCapture;
    const bool keepWhole = whole;
    Settings s;  // as bias frames, see captureDark: the shortest exposure, the highest gain, nothing taken away
    s.autoExposure = 0, s.exposure = 1, s.gain = 79, s.lift = 100, s.antiFlicker = 0, s.whiteBalance = kWbManual, s.darkFrame = 0;
    darkCapture = kBlackCapture, whole = true;
    setSettings(s);
    const int kDark = 640 * (kMaskedRows - 1), kNormal = 640 * 14;  // the last masked row gets some light; the usual window starts 14 rows down
    std::vector<float> sum(640 * kWholeH);
    int n = 0;
    if (start(640, 60)) {
        int64_t q;
        auto wait = [&](int frames) { while (frames-- > 0) if (!takeFrame(&q, 500)) return false; return true; };
        bool ok = wait(8);  // black and gain settle
        // The masked rows are only dark while the sensor isn't measuring its black on them. 0x80: read in between, not a level.
        for (int i = 0; ok && i < 6; i++) {
            testWrite(0x3e, 0x70, 0xFF);
            if (testRead(0x35) != 0x80 && testRead(0x36) != 0x80 && testRead(0x37) != 0x80 && testRead(0x38) != 0x80) break;
            testWrite(0x3e, 0xf3, 0xFF), ok = wait(2);
        }
        for (ok = ok && wait(2); ok && n < 24; n++) {
            const uint8_t *p = takeFrame(&q, 500);
            if (!p) break;
            for (size_t k = 0; k < sum.size(); k++) sum[k] += linear(p[k]);
        }
    }
    stop();
    darkCapture = keepDark, whole = keepWhole;
    setSettings(keep);
    if (n < 12) return;  // no picture: as before, and asked again next time
    double level = 0, match, darkest = 1e9, brightest = 0;
    for (float &v : sum) v /= n, level += v / 64 / sum.size();
    for (int y = 0; y < kMaskedRows - 1; y++) {
        const double m = std::accumulate(&sum[y * 640], &sum[y * 640] + 640, 0.0) / 640 / 64;
        darkest = (std::min)(darkest, m), brightest = (std::max)(brightest, m);
    }
    const bool good = darkest > 8 && brightest < 150;  // neither cut off nor white
    const std::vector<int16_t> masked = maskedPattern(std::vector<float>(sum.begin(), sum.begin() + kDark));
    if (good) if (const std::wstring who = whoseMasked(masked, last); !who.empty()) return rememberCamera(id_, camera_ = who);
    const bool other = good && hasMasked(last), alone = !anySpecks();  // other: its rows say it isn't `last`
    camera_ = whoseSpecks(specks(std::vector<float>(sum.begin() + kNormal, sum.begin() + kNormal + 640 * 480)), last, &match);
    // Much light hides the specks (at a level of 293 the match is half as good). Then it may well be the camera that was there before.
    if (camera_ != last && match < 0.06 && level > 200 && !other) { camera_ = last; return; }
    if (camera_ == last && match < 0.06 && other) camera_ = newCameraName();
    if (good && (match >= 0.06 || camera_ != last || alone)) saveMasked(camera_, masked);
    rememberCamera(id_, camera_);
}

void whoIsWho() {
    for (const auto &p : listDevices()) {
        bool sure;
        cameraOn(cameraId(p), &sure);
        Camera cam;
        if (!sure && cam.open(p)) cam.recognise();
    }
}

std::wstring cameraFor(int entry) {
    for (int look = 0;; look++) {
        const auto all = listDevices();
        std::vector<int> numbers;
        bool allSure = true;
        for (const auto &p : all) {
            bool sure;
            const std::wstring camera = cameraOn(cameraId(p), &sure);
            numbers.push_back(sure || look ? cameraNumber(camera) : 0);  // asking gives a new one a number
            if (sure && numbers.back() == entry) return p;  // the others needn't be looked at, and their lights stay off
            allSure &= sure;
        }
        if (allSure || look) {
            for (int &n : numbers) if (!isListed(n)) n += 1000;  // without an entry of its own yet it takes a free one
            const int i = entryFor(numbers, entry);
            return i < 0 ? L"" : all[i];
        }
        whoIsWho();
    }
}

std::vector<std::wstring> camerasInOrder() {
    auto all = listDevices();
    const std::wstring first = chosenCamera();
    if (all.size() < 2 || first.empty()) return all;
    whoIsWho();
    std::stable_partition(all.begin(), all.end(), [&](const std::wstring &p) { return cameraOn(cameraId(p)) == first; });
    return all;
}

void Camera::stop() {
    if (!reader_.joinable()) return;
    streaming_ = false;
    quit_ = true;
    WinUsb_AbortPipe(usb_, bulkEp_);
    reader_.join();
    tellVideo(camera_, 0);
    const ULONGLONG ran = GetTickCount64() - began_;
    if (dead_ && !restart_) sleepDiary(id_, L"broke off after " + std::to_wstring(ran / 1000) + L" s: " + (deadBy_ == WAIT_TIMEOUT ? L"it sent nothing any more" :
                               deadBy_ == ERROR_INVALID_DATA ? L"it sent no whole picture any more" : L"unplugged, or it failed, Windows error " + std::to_wstring(deadBy_)));
    else if (ran > 3000 && !lastFrame()) sleepDiary(id_, L"sent no picture for " + std::to_wstring(ran / 1000) + L" s");
    std::lock_guard<std::recursive_mutex> lk(usbLock_);
    if (uint8_t v; dead_ && !bridgeAnswers(usb_, 0xe7, v)) return;  // no use, and half a second for each
    regWrite(0xe0, 0x09);  // stop streaming
    if (squeezed_) regArray(bridge_plain, N(bridge_plain));
    if (wide_ || squeezed_) regArray(bridge_narrow, N(bridge_narrow)), wide_ = squeezed_ = false;  // what every other mode and driver expects
    regArray(bridge_2k, N(bridge_2k));  // as other drivers expect
    setLed(false);
    // Bit 0: sensor power-down until the next start; the microphone is not affected. Bit 1 (suspend) off: with it on, as the usual
    // start-up tables leave it, the microphone gives no sound any more once the PC or the USB port has slept (measured 25 December).
    regWrite(0xe7, (regRead(0xe7) | 0x01) & ~0x02);
}

bool Camera::soundStuck() {
    std::lock_guard<std::recursive_mutex> lk(usbLock_);
    uint8_t first, now;
    if (!bridgeAnswers(usb_, 0x22, first)) return false;
    for (int i = 0; i < 50; i++) if (!bridgeAnswers(usb_, 0x22, now) || ((now ^ first) & 15)) return false;
    return !dead_;
}

void Camera::readLoop() {
    DWORD task = 0;  // MMCSS "Capture" class; falls back to a plain high priority
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
    else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    uint8_t *buf = xfer_.data();
    const int TRANSFER_SIZE = squeezed_ ? 2 * SQUEEZED : (std::max)((int)PAYLOAD, (std::min)(transferBytes, kQueued / 2)) / PAYLOAD * PAYLOAD;  // whole payloads: scan() expects one to start each read
    const int NUM_TRANSFERS = kQueued / TRANSFER_SIZE;
    std::vector<OVERLAPPED> ov(NUM_TRANSFERS, OVERLAPPED{});
    std::vector<char> pending(NUM_TRANSFERS, 0);
    auto submit = [&](int i) {
        ResetEvent(ov[i].hEvent);
        pending[i] = WinUsb_ReadPipe(usb_, bulkEp_, buf + i * TRANSFER_SIZE, TRANSFER_SIZE, nullptr, &ov[i]) ||
                     GetLastError() == ERROR_IO_PENDING;
        return pending[i];
    };
    // A camera can stay plugged in and send nothing, or nothing whole. Then it counts as unplugged, so that every program opens it anew.
    const DWORD kSilent = 2000, kBroken = 4000;
    ULONGLONG good = GetTickCount64();
    uint64_t seen = 0;
    bool ok = true;
    for (int i = 0; i < NUM_TRANSFERS; i++) ok = (ov[i].hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr)) && ok;
    for (int i = 0; i < NUM_TRANSFERS && ok; i++) ok = submit(i);
    for (int i = 0; ok && !quit_; i = (i + 1) % NUM_TRANSFERS) {
        ULONG n = 0;
        if (WaitForSingleObject(ov[i].hEvent, kSilent) != WAIT_OBJECT_0) { deadBy_ = WAIT_TIMEOUT; break; }
        BOOL r = WinUsb_GetOverlappedResult(usb_, &ov[i], &n, TRUE);
        if (!r) deadBy_ = GetLastError();
        pending[i] = false;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (!r || quit_) { ok = false; break; }
        scan(buf + i * TRANSFER_SIZE, (int)n, now.QuadPart);
        if (const ULONGLONG t = GetTickCount64(); readyId_ != seen) seen = readyId_, good = t;
        else if (t - good > kBroken) { deadBy_ = ERROR_INVALID_DATA; break; }
        if (restart_) break;
        if (!(ok = submit(i))) deadBy_ = GetLastError();
        if (lastType_ == FIRST || lastType_ == INTER) {  // tell a row-by-row consumer how far the frame is
            std::lock_guard<std::mutex> lk(frameLock_);
            buildRows_ = (int)(len_ / w_);
            frameCv_.notify_all();
        }
    }
    WinUsb_AbortPipe(usb_, bulkEp_);  // also when stopped: one may have been asked for after stop() did this
    for (int i = 0; i < NUM_TRANSFERS; i++) {
        ULONG n;
        if (pending[i]) WinUsb_GetOverlappedResult(usb_, &ov[i], &n, TRUE);
        if (ov[i].hEvent) CloseHandle(ov[i].hEvent);
    }
    if (mm) AvRevertMmThreadCharacteristics(mm);
    std::lock_guard<std::mutex> lk(frameLock_);
    dead_ = !quit_;
    frameCv_.notify_all();
}

const uint8_t *Camera::takeFrame(int64_t *qpc, DWORD timeoutMs, uint64_t *id) {
    std::unique_lock<std::mutex> lk(frameLock_);
    if (!frameCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return (readyId_ > takenId_ && suits(readyId_)) || dead_; }) ||
        readyId_ <= takenId_)
        return nullptr;
    taken(takenId_ = readyId_);
    held_ = ready_;  // the previously held buffer goes back to the reader
    if (qpc) *qpc = readyQpc_;
    if (id) *id = readyId_;
    return buf_[held_].data();
}

const uint8_t *Camera::beginFrame(uint64_t *id, DWORD timeoutMs) {
    std::unique_lock<std::mutex> lk(frameLock_);
    auto fresh = [&] { return buildId_ > begunId_ && suits(buildId_) && (buildRows_ >= 0 || readyId_ == buildId_); };
    if (!frameCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return fresh() || dead_; }) || !fresh())
        return nullptr;
    taken(*id = buildId_);
    held_ = readyId_ == buildId_ ? ready_ : building_;  // already complete, or still arriving
    return buf_[held_].data();
}

int Camera::waitRows(uint64_t id, int rows, int64_t *qpc, DWORD timeoutMs) {
    std::unique_lock<std::mutex> lk(frameLock_);
    auto state = [&] {  // h: complete, -1: dropped or dead, else rows in so far
        if (readyId_ == id) return h_;
        if (buildId_ != id || buildRows_ < 0 || dead_) return -1;
        return buildRows_;
    };
    if (!frameCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { int r = state(); return r < 0 || r >= rows; }))
        return -1;  // stalled
    int r = state();
    if (r == h_) { takenId_ = id; if (qpc) *qpc = readyQpc_; }
    return r;
}

// Narrow rows to ones of 640: the 32 missing on either side mirror what is beside them, colour for colour. Returns the bytes in data now;
// a row that isn't whole yet waits in part_.
int Camera::widen(const uint8_t *&data, int len) {
    const int side = (640 - kNarrow) / 2;
    wide640_.resize((size_t)(PAYLOAD / kNarrow + 2) * 640);
    uint8_t *to = wide640_.data();
    for (const uint8_t *p = data; len > 0;) {
        const int n = (std::min)(len, kNarrow - parts_);
        memcpy(part_ + parts_, p, n), parts_ += n, p += n, len -= n;
        if (parts_ < kNarrow) break;
        parts_ = 0;
        memcpy(to + side, part_, kNarrow);
        for (int i = 0; i < side; i++) to[i] = part_[side - i], to[side + kNarrow + i] = part_[kNarrow - 2 - i];
        to += 640;
    }
    data = wide640_.data();
    return (int)(to - data);
}

// Payloads are PAYLOAD bytes with a 12-byte UVC-style header. A frame starts when FID or PTS
// changes and ends at EOF with exactly width*height bytes.
void Camera::scan(const uint8_t *data, int remaining, int64_t qpc) {
    const uint32_t frameSize = (uint32_t)(w_ * h_);
    while (remaining > 0) {
        int len = (std::min)(remaining, squeezed_ ? (int)SQUEEZED : (int)PAYLOAD);
        if (data[0] != 12 || len < 12 || (data[1] & 0x40) || !(data[1] & 0x04)) {  // bad header, ERR, no PTS
            add(DISCARD, nullptr, 0, qpc);
        } else {
            uint32_t pts = data[2] | data[3] << 8 | data[4] << 16 | (uint32_t)data[5] << 24;
            int fid = data[1] & 1;
            const bool first = pts != lastPts_ || fid != lastFid_;
            const uint8_t *p = data + 12;
            int n = len - 12;
            if (narrow_) { if (first) parts_ = 0; n = widen(p, n); }
            if (squeezed_) {  // the rows that are done with this piece
                if (first) jpeg_.begin(w_, h_), jpegRows_ = 0;
                const int rows = jpeg_.feed(p, n, jpegOut_.data()), before = jpegRows_;
                if (rows < 0) { add(DISCARD, nullptr, 0, qpc), lastPts_ = pts, lastFid_ = fid, remaining -= len, data += len; continue; }
                p = jpegOut_.data() + (size_t)before * w_, n = (rows - before) * w_, jpegRows_ = rows;
            }
            if (first) {
                if (lastType_ == INTER) add(DISCARD, nullptr, 0, qpc);  // previous frame incomplete
                lastPts_ = pts;
                lastFid_ = fid;
                add(FIRST, p, n, qpc);
            } else if (data[1] & 0x02) {  // EOF
                lastPts_ = 0;
                if (len_ + n != frameSize) add(DISCARD, nullptr, 0, qpc);
                else add(LAST, p, n, qpc);
            } else {
                add(INTER, p, n, qpc);
            }
        }
        remaining -= len;
        data += len;
    }
}

void Camera::add(int type, const uint8_t *data, int len, int64_t qpc) {
    if (type == DISCARD && (lastType_ == FIRST || lastType_ == INTER)) {
        badFrames++;
        // Two close together: most likely another camera's data comes at the same moments, and would for seconds. See stepAside.
        if (lastBroke_ && buildId_ - lastBroke_ < (uint64_t)fps_ / 10) lastBroke_ = 0, crowded_ = true, setCv_.notify_all();
        else lastBroke_ = buildId_;
        std::lock_guard<std::mutex> lk(frameLock_);
        buildRows_ = -1;  // a row-by-row consumer drops it
        frameCv_.notify_all();
    }
    if (type == FIRST) {
        len_ = followed_ = 0, hotAt_ = 0;
        darkUse_ = !darkCapture;
        mostRed_ = mostBlue_ = 256;
        if (darkUse_) {
            const uint64_t key = shownAt(buildId_ + 1).key;
            // 4 linear codes per register step is all the sensor can say; 0.95: the dark pattern moves it a little.
            auto most = [](int reg) { return reg > 0 && reg < 64 ? (int)encodedAt(reg * 4 * 0.95) : 256; };
            mostRed_ = most(key >> 8 & 255), mostBlue_ = most(key >> 24 & 255);
            const bool maps = darkOn_ && (darkLoaded_ || usual_);
            float steps[2][64], squeeze = 0;  // the encoder's, known after the first picture
            if (squeezed_ && maps && jpeg_.steps(steps)) for (auto &table : steps) for (float s : table) squeeze += s;
            auto fits = [&](const DarkOff &d) { return d.key == key && d.maps == maps && d.squeeze == squeeze; };
            if (!fits(darkOff_[darkNow_])) {
                darkNow_ ^= 1;
                DarkOff &d = darkOff_[darkNow_];
                if (!fits(d)) d.key = key, d.maps = maps, d.squeeze = squeeze, darkOffsetsFor(maps ? dark_ : flat_, key, d.off.data(), squeeze ? steps : nullptr), evenPixelsFor(key, d.even);
            }
            evenUse_ = darkOn_ && !pixelsBy_.empty();
        }
        std::lock_guard<std::mutex> lk(frameLock_);
        for (int i = 0; i < 3; i++)  // never a buffer that is lent out or waiting to be taken
            if (i != ready_ && i != held_) { building_ = i; break; }
        buildId_++;
        buildRows_ = 0;
    } else if (lastType_ == DISCARD) {
        if (type == LAST) { lastType_ = type; len_ = 0; }
        return;
    } else if (lastType_ == LAST) {
        return;
    }
    if (len > 0) {
        if (len_ + len > (uint32_t)(w_ * h_)) {
            badFrames++;
            type = DISCARD;
            len_ = 0;
            std::lock_guard<std::mutex> lk(frameLock_);
            buildRows_ = -1;
        }
        else {
            uint8_t *dst = &buf_[building_][len_];
            if (darkUse_) {
                const int16_t *off = &darkOff_[darkNow_].off[len_];
                if (evenUse_) evenPixels(data, len_, len, w_, darkOff_[darkNow_].off.data(), pixelsBy_.data(), darkOff_[darkNow_].even, dst);
                else for (int i = 0; i < len; i++) dst[i] = encoded(linear(data[i]) - off[i]);
            } else memcpy(dst, data, len);
            len_ += len;
            const uint32_t to = len_ % w_ ? len_ - 1 : len_;  // the last pixel's right neighbour isn't there yet
            if (darkUse_ && (mostRed_ < 256 || mostBlue_ < 256) && to > followed_) followGreen(buf_[building_].data(), w_, followed_, to, mostRed_, mostBlue_), followed_ = to;
            if (darkUse_ && darkOn_) fillHot(buf_[building_].data(), w_, hot_, hotAt_, len_);
        }
    }
    lastType_ = type;
    if (type == LAST) {
        len_ = 0;
        std::lock_guard<std::mutex> lk(frameLock_);
        ready_ = building_;
        readyQpc_ = qpc;
        readyId_ = buildId_;
        buildRows_ = h_;
        frameCv_.notify_all();
    }
}

// Only what the sensor is set by: any change here writes its exposure, gain and colours again and may start black anew, so until
// 28 December every slider for the finished picture, as LumaSharpen's, disturbed the camera. What isn't listed can't reach it.
Settings Camera::sensorsOwn(const Settings &all) {
    static int Settings::*const kOwn[] = {&Settings::autoExposure, &Settings::exposure, &Settings::gain, &Settings::lift, &Settings::antiFlicker, &Settings::flickerSoft,
        &Settings::keepBright, &Settings::hdr, &Settings::lowLatency, &Settings::compress, &Settings::whiteBalance, &Settings::kelvin, &Settings::red, &Settings::green, &Settings::blue, &Settings::darkFrame};
    Settings own;
    for (auto p : kOwn) own.*p = all.*p;
    return own;
}

void Camera::setSettings(const Settings &all) {
    const Settings s = sensorsOwn(all);
    {
        std::lock_guard<std::mutex> lk(setLock_);
        if (s == wanted_) return;
        wanted_ = s;
        dirty_ = true;
        if (streaming_ && wantsSqueezed(s) != squeezed_) restart_ = true;
    }
    setCv_.notify_all();
}

Settings Camera::settings() {
    std::lock_guard<std::mutex> lk(setLock_);
    return wanted_;
}

void Camera::setAuto(const AutoValues &v) {
    std::lock_guard<std::mutex> lk(setLock_);
    auto_ = v;
    autoDirty_ = true;
    setCv_.notify_all();
}

Camera::Live Camera::live() {
    uint64_t id;
    { std::lock_guard<std::mutex> f(frameLock_); id = begunId_; }
    std::lock_guard<std::mutex> lk(setLock_);
    Live l = id ? shownAt(id).live : live_;
    l.squeezed = squeezed_;
    return l;
}

static uint8_t gainReg(int step) {
    static const uint8_t range[] = {0x00, 0x10, 0x30, 0x70, 0xF0};  // each of these bits doubles, the low four add 1/16 steps
    return (uint8_t)(range[step >> 4] | (step & 15));
}

static int stepFrom(int reg) { return (((reg & 0x80) != 0) + ((reg & 0x40) != 0) + ((reg & 0x20) != 0) + ((reg & 0x10) != 0)) << 4 | (reg & 15); }

// Writes changed settings, and what automatic exposure and white balance ask for, to the sensor.
// Two cameras at 640 x 480 and 120 fps on one USB controller: each sends blocks of 4 KB, 104 us apart, and how the two fall together
// decides whether nothing gets lost or a fifth. They drift by some 7 us a second, so a bad start stayed bad for seconds (measured
// 29 December). Longer rows for the 0.6 ms between two writes make this one 30 to 75 us later, somewhere else in that pattern.
// shortcut: a guess, not the best place (none was clean for both), and with very short exposures some 40 rows get up to 12 % more light once.
void Camera::stepAside() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    std::lock_guard<std::recursive_mutex> u(usbLock_);
    sccbWrite(0x2b, (uint8_t)(std::min)(longer_ + 40 + (int)(now.QuadPart % 61), 255));  // clocks added to each row
    sccbWrite(0x2b, longer_);
    if (squeezed_ && coarse_ < 8) regWrite(0x4e, coarse_ *= 2);  // or it is too much for this port: smaller files, until the next start
}

void Camera::controlLoop() {
    std::unique_lock<std::mutex> lk(setLock_);
    bool again = true;  // apply() may have written another exposure
    bool left = false;  // turns ended only for the blue boost: the sensor is as they left it, and shownAt knows how
    while (!quitControl_) {
        if (turnsOn_ && plan_.colours != (colours_ && wbKey_)) lk.unlock(), planAgain(), lk.lock();
        const bool learn = blackDue();
        setCv_.wait_for(lk, std::chrono::milliseconds(learn ? 0 : 500), [&] { return (dirty_ && !fresh_) || (autoDirty_ && !fresh_) || crowded_ || quitControl_; });
        if (quitControl_) break;
        if (crowded_.exchange(false) && streaming_) lk.unlock(), stepAside(), lk.lock();
        if (dirty_ && !fresh_) {  // until start() has initialised the sensor, it applies everything itself
            Settings s = wanted_, old = applied_;
            dirty_ = false;
            const int had = liveLines_, hadStep = liveStep_;
            lk.unlock();
            const Plan p = s.autoExposure ? Plan() : plan(s, s.exposure, s.gain);
            const bool flips = s.whiteBalance == kWbManual && boostFor(s.blue) != blueBoost_, on = turnsOn_;
            // Under automatic exposure most changes don't concern them (a slider for the picture, say). Stopping them shows for a moment.
            const bool stay = on && !flips && s.autoExposure && old.autoExposure && s.hdr == old.hdr && s.lowLatency == old.lowLatency;
            if (on && !stay && (!p.on || flips)) midFrame(stopTurns()), left = s.autoExposure != 0;
            { std::lock_guard<std::recursive_mutex> u(usbLock_); apply(s, &old); }
            lk.lock();
            applied_ = s;
            setLiveManual(s);  // what was just written
            if (p.on) startTurns(p, on && flips ? frameLines() - 2 : had, on ? hadStep : p.step);
            publishLive(lastFrame() + 3, left);
            again = !stay;
            autoDirty_ = auto_.lines >= 0 || auto_.red >= 0;  // apply() may have written over ours
        } else if (autoDirty_ && !fresh_) {
            AutoValues v = auto_;
            Settings s = applied_;
            autoDirty_ = false;
            lk.unlock();
            const bool ae = s.autoExposure != 0, wb = s.whiteBalance != kWbManual && v.red >= 0;  // else: values from before a change to manual
            const int step = !ae || v.gain < 0 ? live_.gain : stepFrom(v.gain);
            Plan p = ae && v.lines >= 0 ? plan(s, v.lines, step, v.less) : Plan();
            if (!ae && (turnsOn_ || left)) if (p = plan(s, s.exposure, s.gain); !p.on) p = plan_;
            const bool flips = wb && (!wbKey_ || ((turnsOn_ || p.on) && boostFor(v.blue) != blueBoost_));  // the boost has to come with its gains and can't be written while they take turns
            const bool leaves = flips && turnsOn_ && (!ae || p.on);
            if (flips) p.on = false;
            uint64_t after = 0;
            if (turnsOn_ && !p.on) after = stopTurns(), again = true;
            const bool expose = ae && v.lines >= 0 && !p.on && !leaves && (again || v.lines != liveLines_);
            // The sensor takes a new gain at the start of the next frame, and a new exposure one frame after that (measured 24 December in
            // eight modes). So the gain is written a frame later, or each step of automatic exposure gives a frame of the wrong
            // brightness; and both while a frame is read out, as in the pause between two it is a matter of luck which one is next.
            uint64_t from = midFrame(after) + (expose ? 2 : 1);
            again = false;
            if (p.on) startTurns(p, left ? frameLines() - 2 : liveLines_, liveStep_);
            left = leaves;
            if (expose) {
                {
                    std::lock_guard<std::recursive_mutex> u(usbLock_);
                    sccbWrite(0x08, (uint8_t)(v.lines >> 8));
                    sccbWrite(0x10, (uint8_t)v.lines);
                }
                if (v.gain >= 0) from = midFrame(from - 1) + 1;
            }
            if (ae && v.gain >= 0 && !p.on && !leaves) {
                std::lock_guard<std::recursive_mutex> u(usbLock_);
                writeGain(step);
            }
            if (wb) writeWb(v.red, v.green, v.blue);
            lk.lock();
            if (ae && v.lines >= 0) live_.exposure = liveLines_ = v.lines;
            if (ae && v.gain >= 0) {
                if (!leaves) liveStep_ = p.on ? p.step : step;  // else nothing was written: taken for written, it stayed wrong (28 December)
                live_.lift = v.lift;
                live_.gain = step;
            }
            if (wb) setLiveWb(v.red, v.green, v.blue);
            publishLive(from, leaves);
            if (flips) autoDirty_ = true;  // now they can go on
        } else if (learn) {
            const int key = (int)(liveKey_ & 255);
            lk.unlock();
            holdBlack(key);
            if (heldBlack_ == key) planAgain();
            lk.lock();
        }
    }
}

// Waits until a frame is being read out, not over half of it yet, and gives its number: the first such frame from `id` on.
uint64_t Camera::midFrame(uint64_t id) {
    std::unique_lock<std::mutex> f(frameLock_);
    frameCv_.wait_for(f, std::chrono::milliseconds(4000 / fps_ + 10), [&] { return (buildId_ >= id && buildRows_ > 0 && buildRows_ < h_ / 2) || dead_ || quit_; });
    return buildId_;
}

// Does something with the sensor while picture `id` or a later one is read out; turnLoop may have the bus until too late. Gives which one.
template <class F> uint64_t Camera::inPicture(uint64_t id, F what) {
    for (;; id++) {
        id = midFrame(id);
        std::lock_guard<std::recursive_mutex> u(usbLock_);
        { std::lock_guard<std::mutex> f(frameLock_); if ((buildId_ != id || buildRows_ >= h_ * 3 / 4) && !dead_ && !quitControl_) continue; }
        what();
        return id;
    }
}

void Camera::frameEnd() {
    std::unique_lock<std::mutex> f(frameLock_);
    const uint64_t id = readyId_;
    frameCv_.wait_for(f, std::chrono::milliseconds(2000 / fps_ + 10), [&] { return readyId_ != id || dead_ || quit_; });
}

// The sensor sets black anew for every frame and every colour, from a few covered rows. In the dark that estimate is noisy: at gain 63
// each colour's level jumped by 1.2 codes (of 256, gamma undone) from frame to frame, each on its own, so dark pictures flickered in
// colour. So its offsets are averaged over kBlackFrames, then held (measured 23 December: jumps of 0.1 are left). They depend on the
// gain and the blue boost, not on the exposure.
bool Camera::blackDue() const {  // with setLock_ held
    if (!streaming_ || dead_ || fresh_ || darkCapture) return false;
    const int key = (int)(liveKey_ & 255);
    return key != heldBlack_ || GetTickCount64() - black_[key].at > kBlackLife;
}

// The sensor sets black by itself again, and what was learnt is forgotten: another mode or target.
void Camera::freeBlack() {
    sccbWrite(0x3e, 0xf3), heldBlack_ = learning_ = kBlackAuto;
    for (BlackMean &b : black_) b = {};
}

// Waits until pictures have had the gain in liveKey_ for three frames, which the sensor's black needs. While two exposures take turns, a
// gain waits for its rows, so it comes up to three pictures later than publishLive was told.
void Camera::gainSettled() {
    const uint64_t to = keyFrom_ + (turnsOn_ ? 6 : 3);
    for (int i = 0; i < 12 && lastFrame() < to && !dead_ && !quitControl_; i++) frameEnd();
}

void Camera::holdBlack(int key) {
    BlackMean &b = black_[key];
    if (b.n >= kBlackFrames && GetTickCount64() - b.at > kBlackLife) b = {};  // the sensor warms up
    if (b.n < kBlackFrames) {
        if (heldBlack_ != kBlackAuto || key != learning_) {
            planAgain();  // no gains in turn meanwhile
            if (heldBlack_ != kBlackAuto) {
                for (int i = 0; i < 3; i++) frameEnd();  // see writeGain
                inPicture(0, [&] { sccbWrite(0x3e, 0xf3); });  // between two, one picture came out up to twice as bright (30 December)
                heldBlack_ = kBlackAuto;
            }
            gainSettled();
            for (int i = 0; i < 3; i++) frameEnd();  // the first estimates
            learning_ = key;
        }
        uint8_t o[4];
        uint64_t at = midFrame(0);
        for (int c = 0; c < 4; c++) {
            // The offsets are set just before the picture, while the covered rows are read. A reading then is wrong, and now and then
            // made a whole picture black. The four take 2 ms, too long for one picture at the highest rates, and with turnLoop's writes
            // in the same picture from about 120 fps up (30 December: one in seven dark until black was held).
            if (!c || fps_ > (turnsOn_ ? 75 : 150)) at = midFrame(at + 1);
            at = inPicture(at, [&] { o[c] = sccbRead((uint8_t)(0x35 + c)); });
        }
        if (key != (int)(liveKey_ & 255)) return;
        if (o[0] == 0x80 || o[1] == 0x80 || o[2] == 0x80 || o[3] == 0x80) { if (++b.odd < 200) return; }  // read in between: not set yet
        for (int c = 0; c < 4; c++) b.seen[c][b.n] = o[c];
        b.n++, b.at = GetTickCount64();
        return;
    }
    // Held first, as it is, then the offsets: at 250 fps the five writes often took longer than what was left of a picture, and the sensor
    // began to set black anew in between. That was held then: up to 16 codes too low, so blue was gone (28 December: 9 of 18 times).
    if (heldBlack_ == kBlackAuto) {
        // Something of the sensor's own is held along with them, and it needs these after a new gain: held too early, all was 17 codes too
        // bright from then on (4x, 30 December).
        gainSettled();
        learning_ = key;
        if (key != (int)(liveKey_ & 255)) return;
        inPicture(0, [&] { sccbWrite(0x3e, 0x70); });
        heldBlack_ = kBlackLoose;  // with bits 0 and 1 both set the offsets would not stay
    }
    const uint64_t at = midFrame(midFrame(0) + 1);
    auto waits = [&] {  // for turnLoop's writes of this frame, which would come too late after these
        { std::lock_guard<std::mutex> lk(shownLock_); if (!turnsOn_ || turns_.last >= at) return false; }
        std::lock_guard<std::mutex> f(frameLock_);
        return buildId_ == at && !dead_;
    };
    while (waits()) Sleep(0);
    std::lock_guard<std::recursive_mutex> u(usbLock_);
    for (int c = 0; c < 4; c++) {  // the mean of the middle half: a reading that went wrong is far off
        std::sort(b.seen[c], b.seen[c] + kBlackFrames);
        int sum = 0;
        for (int i = kBlackFrames / 4; i < kBlackFrames * 3 / 4; i++) sum += b.seen[c][i];
        sccbWrite((uint8_t)(0x35 + c), (uint8_t)((sum + kBlackFrames / 4) / (kBlackFrames / 2)));
    }
    heldBlack_ = key;
}

// The long exposure is always the whole frame: after a shorter one any other comes out wrong, up to twice as bright (measured
// 25 December). What that is too much for the picture asked for is put right by Processor, and it is less noise. Where the picture
// needs so little light that the short one would hardly be shorter, there is nothing to gain.
// The darker one loses gain first, down to 1x: that costs a fifth more noise, a quarter of the exposure four times as much (measured
// 28 December), and under lamps both see the same light. Only while black is held, though: at 320 x 240 the sensor's own goes wrong for
// three frames whenever the gain passes a doubling.
Camera::Plan Camera::plan(const Settings &s, int lines, int step, int less) const {
    Plan p;
    p.step = p.asked = (std::min)(step, mostStep()), p.lines = lines, p.less = less;
    if (!takesTurns(s, fps_) || darkCapture || whole || less < 1) return p;
    const int most = frameLines() - 2;
    const double total = lines * gainOf(p.step);
    const int g = total > most ? stepOf(total / most) : 0;
    p.byGain = fps_ <= kGainTurns && heldBlack_ != kBlackAuto && black_[g | blueBoost_ << 7].n >= kBlackFrames;
    p.colours = colours_ && wbKey_;
    const double colour = p.colours ? 64.0 / (std::max)((int)(wbKey_ >> 16 & 255), 1) : 1;  // green's gain, against the long one's
    const double want = total / less / colour;
    p.shortStep = !p.byGain ? g : want > most ? (std::min)(stepOf(want / most), g) : 0;
    p.shortLines = p.byGain && want > most ? most : (std::min)((std::max)((int)lround(want / gainOf(p.shortStep)), 4), most);
    p.on = total >= p.shortLines * gainOf(p.shortStep) * colour * (turnsOn_ ? 1.5 : 1.9)
        && total * (turnsOn_ ? 20 : 16) >= most;  // brighter still, and the long one is of no use: only the short ones would show anything, at half the rate
    if (p.on) p.step = g;
    return p;
}

void Camera::startTurns(const Plan &p, int lines, int step) {
    plan_ = p;
    {
        std::lock_guard<std::mutex> lk(shownLock_);
        turns_.shortLines = p.shortLines, turns_.step[0] = p.step, turns_.step[1] = p.shortStep;
        if (!turnsOn_) {
            turns_.wb[0] = wbKey_ & kWbBits;
            turns_.n = turns_.m = 1, turns_.sent[0] = {0, lines, 0}, turns_.gains[0] = {0, step, turns_.wb[0]}, turns_.ending = false;
        }
        turns_.wb[1] = p.colours ? kWbDark : 0;
        // The first still has the lines from before, so the long one's gains, whichever it is: a dark one on its own is mostly noise.
        if (!turnsOn_) turns_.due[0] = turns_.due[1] = {turns_.step[0], turns_.wb[0]};
        turnsOn_ = true;
    }
    setCv_.notify_all();
}

void Camera::planAgain() {
    if (!turnsOn_) return;
    Settings s;
    { std::lock_guard<std::mutex> lk(setLock_); s = applied_; }
    if (const Plan p = plan(s, plan_.lines, plan_.asked, plan_.less); p.on && (p.byGain != plan_.byGain || p.colours != plan_.colours)) startTurns(p, 0, 0);
}

// At 320 x 240 the sensor sets black 30 codes too low in the first picture after its gain passes a doubling, and 15 in the third
// (measured 28 December). So its offsets are held meanwhile, unless they are anyway; holdBlack lets go of them.
void Camera::writeGain(int step) {
    if (streaming_ && w_ == 320 && heldBlack_ == kBlackAuto && !darkCapture && lastFrame() >= 4) sccbWrite(0x3e, 0x70), heldBlack_ = kBlackLoose;
    sccbWrite(0x00, gainReg(step));
}

// Ends with a long one and its gains, as what follows may be of any length. Not with setLock_ held.
uint64_t Camera::stopTurns() {
    { std::lock_guard<std::mutex> lk(shownLock_); turns_.ending = true; }
    for (int i = 0; i < 200 && turnsOn_ && streaming_ && !dead_; i++) Sleep(1);
    turnsOn_ = false;
    std::lock_guard<std::mutex> lk(shownLock_);
    return turns_.last + 1;
}

void Camera::turnLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    uint64_t last = 0, bad = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(setLock_);
            setCv_.wait_for(lk, std::chrono::milliseconds(500), [&] { return quitControl_ || (turnsOn_ && streaming_); });
            if (quitControl_) return;
            if (!turnsOn_ || !streaming_) { last = 0; continue; }
        }
        uint64_t id;
        {
            std::unique_lock<std::mutex> f(frameLock_);
            if (!frameCv_.wait_for(f, std::chrono::milliseconds(200), [&] { return buildId_ != last && buildRows_ > 0 && buildRows_ < h_ / 2; })) continue;
            id = buildId_;
        }
        if (!last || id % 1000 == 0) bad = badFrames;
        if (badFrames - bad > 8) colours_ = false;
        if (w_ == 320 && id < 5) { last = id; continue; }  // its black is wrong until then (see writeGain), which counts many times in a short one
        std::lock_guard<std::recursive_mutex> u(usbLock_);
        int lines, had, step, hadStep;
        uint32_t wb, hadWb;
        float between;
        bool ending;
        {
            std::lock_guard<std::mutex> lk(shownLock_);
            if (!turnsOn_) continue;
            ending = turns_.ending, had = turns_.sent[(turns_.n - 1) & 15].lines;
            hadStep = turns_.gains[(turns_.m - 1) & 15].step, hadWb = turns_.gains[(turns_.m - 1) & 15].wb;
            lines = ending || id % 2 == 0 ? frameLines() - 2 : turns_.shortLines;  // the frame after next: even ones are long
            const int k = !ending && id % 2 == 0;                                  // the next frame
            step = turns_.due[k].step, wb = turns_.due[k].wb;  // its lines were written a frame ago: gains of a newer plan made it up to 3.5 times too dark (30 December)
            const int then = !ending && id % 2;
            turns_.due[then] = {turns_.step[then], turns_.wb[then && turns_.wb[1]]};
            const double green = turns_.wb[1] ? 64.0 / (std::max)((int)(turns_.wb[0] >> 16 & 255), 1) : 1;
            between = (float)sqrt((frameLines() - 2) * gainOf(turns_.step[0]) * turns_.shortLines * gainOf(turns_.step[1]) * green);
        }
        if (step != hadStep) writeGain(step);  // first, as they are due sooner
        for (int c = 0; c < 3; c++) if (const uint8_t v = (uint8_t)(wb >> (8 + 8 * c)); v != (uint8_t)(hadWb >> (8 + 8 * c))) sccbWrite((uint8_t)(c == 2 ? 0x01 : 0x02 + c), v);
        bool late;
        { std::lock_guard<std::mutex> f(frameLock_); late = buildId_ != id; }
        const int gainsLate = late;
        if (lines >> 8 != had >> 8) sccbWrite(0x08, (uint8_t)(lines >> 8));
        if ((lines ^ had) & 255) sccbWrite(0x10, (uint8_t)lines);
        { std::lock_guard<std::mutex> f(frameLock_); if (late = buildId_ != id; late && lines != had) doubtful_ = id + 2; }
        std::lock_guard<std::mutex> lk(shownLock_);
        turns_.gains[turns_.m++ & 15] = {id + 1 + gainsLate, step, wb};
        turns_.sent[turns_.n++ & 15] = {id + (late ? 3 : 2), lines, between}, turns_.last = last = id;
        if (ending) turnsOn_ = false;
    }
}

// Writes the registers for s that differ from old (all of them without old).
void Camera::apply(const Settings &s, const Settings *old) {
    auto changed = [&](auto Settings::*f) { return !old || s.*f != old->*f; };
    darkOn_ = s.darkFrame != 0;
    if (changed(&Settings::darkFrame)) {
        const uint8_t t = (uint8_t)(darkCapture && darkCapture != kBlackTarget ? darkCapture : wide_ ? kFastBlackTarget : kBlackTarget);
        for (uint8_t r = 0x42; r <= 0x45; r++) sccbWrite(r, t);
        freeBlack();
    }
    if (!old) sccbWrite(0x13, 0xf0), sccbWrite(0x64, sccbRead(0x64) & 0xFC);  // the sensor's own automatic exposure, gain and white balance off
    if (!s.autoExposure) {
        const Plan p = plan(s, s.exposure, s.gain);
        const bool turns = changed(&Settings::autoExposure) || changed(&Settings::hdr) || changed(&Settings::lowLatency);
        if ((changed(&Settings::exposure) || turns) && (!p.on || !old)) {  // two exposures are written by turnLoop; the first frame is a long one
            const int lines = p.on ? frameLines() - 2 : s.exposure;
            sccbWrite(0x08, (uint8_t)(lines >> 8));
            sccbWrite(0x10, (uint8_t)lines);
        }
        if (!turnsOn_ && (changed(&Settings::gain) || turns || (s.hdr && changed(&Settings::exposure)))) writeGain(p.step);
    }
    if (changed(&Settings::keepBright)) keepBright_ = s.keepBright && !darkCapture;
    if (s.whiteBalance == kWbManual && (changed(&Settings::keepBright) || changed(&Settings::whiteBalance) || changed(&Settings::red) || changed(&Settings::green) || changed(&Settings::blue)))
        writeWb(s.red, s.green, s.blue);
}

// White balance gains, automatic or from the sliders.
void Camera::writeWb(int red, int green, int blue) {
    const bool boosted = blueBoost_;
    blueBoost_ = boostFor(blue);
    // The gains wait for the next frame, the boost works at once, on the rows still to come (measured). So a change
    // of the boost goes out between two frames, one frame after its gains; else one picture flashes blue.
    const bool change = blueBoost_ != boosted && streaming_;
    if (change) frameEnd();
    if (blueBoost_) blue = (int)lround(blue / kBlueBoost);
    const double less = keepBright_ ? reserveOf(green) : 1;
    if (turnsOn_) {  // the boost stays: see controlLoop
        std::lock_guard<std::mutex> lk(shownLock_);
        turns_.wb[0] = (uint32_t)lround(red / less) << 8 | (uint32_t)lround(green / less) << 16 | (uint32_t)lround(blue / less) << 24;
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> u(usbLock_);
        sccbWrite(0x01, (uint8_t)lround(blue / less));
        sccbWrite(0x02, (uint8_t)lround(red / less));
        sccbWrite(0x03, (uint8_t)lround(green / less));
    }
    if (change) frameEnd();
    sccbWrite(0x4d, blueBoost_ ? 0x0c : 0);
}

void Camera::setLiveManual(const Settings &s) {
    if (!s.autoExposure) {
        live_.exposure = liveLines_ = s.exposure, live_.gain = (std::min)(s.gain, mostStep()), liveStep_ = plan(s, s.exposure, s.gain).step;
        live_.lift = (float)(s.lift / 100.0 * gainOf(s.gain) / gainOf(live_.gain));
    }
    if (s.whiteBalance == kWbManual) setLiveWb(s.red, s.green, s.blue);
}

void Camera::publishLive(uint64_t from, bool turned) {
    live_.lines = liveLines_;
    const int before = (int)(liveKey_ & 255);
    liveKey_ = (uint64_t)(liveLines_ & 0xFFFF) << 32 | (uint32_t)liveStep_ | wbKey_;
    if (!from || (int)(liveKey_ & 255) != before) keyFrom_ = from;
    std::lock_guard<std::mutex> lk(shownLock_);
    if (shown_.size() >= 16) shown_.erase(shown_.begin());
    shown_.push_back({from, live_, liveKey_, turned || turnsOn_});
}
Camera::Shown Camera::shownAt(uint64_t id) {
    std::lock_guard<std::mutex> lk(shownLock_);
    if (shown_.empty()) return {};
    size_t i = shown_.size() - 1;
    while (i && shown_[i].from > id) i--;
    Shown s = shown_[i];
    if (s.turns) {
        int k = turns_.n - 1, j = turns_.m - 1;
        while (k > 0 && k > turns_.n - 16 && turns_.sent[k & 15].from > id) k--;
        while (j > 0 && j > turns_.m - 16 && turns_.gains[j & 15].from > id) j--;
        const auto &e = turns_.sent[k & 15];
        const auto &g = turns_.gains[j & 15];
        auto times = [&](int c) { return (float)(std::max)((int)(s.key >> (8 + 8 * c) & 255), 1) / (std::max)((int)(g.wb >> (8 + 8 * c) & 255), 1); };  // asked for, against what it got
        Live &l = s.live;
        l.lines = e.lines, l.own = (float)gainOf(g.step);
        const double got = l.lines * l.own / times(1);
        l.turn = got > e.between ? kLong : kShort;
        l.light = (float)(got / ((std::max)(l.exposure, 1) * gainOf(l.gain)));
        l.redTimes = times(0) / times(1), l.blueTimes = times(2) / times(1);
        s.key = (s.key & 0x80) | (uint64_t)l.lines << 32 | g.wb | (uint32_t)g.step;
    }
    return s;
}
uint64_t Camera::lastFrame() {
    std::lock_guard<std::mutex> lk(frameLock_);
    return readyId_;
}
double Camera::reserveOf(int green) { return (std::min)((std::max)(green / 64.0, 1.0), 2.0); }

void Camera::followGreen(uint8_t *p, int w, uint32_t from, uint32_t to, int mostRed, int mostBlue) {
    while (from < to) {
        const uint32_t x0 = from % w, y = from / w, end = (std::min)(to, (y + 1) * w);
        const int most = y & 1 ? mostBlue : mostRed;
        if (most < 256) for (uint32_t i = from + ((x0 ^ y ^ 1) & 1); i < end; i += 2) {  // red: odd columns of even rows; blue: even ones of odd rows
            if (p[i] < most) continue;
            const uint32_t x = i % w;
            const int green = x == 0 ? p[i + 1] : x == (uint32_t)w - 1 ? p[i - 1] : (p[i - 1] + p[i + 1] + 1) >> 1;
            if (green > p[i]) p[i] = (uint8_t)green;
        }
        from = end;
    }
}

void Camera::setLiveWb(int red, int green, int blue) {
    live_.red = red, live_.green = green, live_.blue = blue;
    int b = blueBoost_ ? (int)lround(blue / kBlueBoost) : blue;
    const double less = keepBright_ ? reserveOf(green) : 1;
    live_.reserve = (float)less, red = (int)lround(red / less), green = (int)lround(green / less), b = (int)lround(b / less);  // as writeWb
    wbKey_ = (uint32_t)blueBoost_ << 7 | (uint32_t)(red & 255) << 8 | (uint32_t)(green & 255) << 16 | (uint32_t)(b & 255) << 24;
}

double gainOf(int step) { return (1 << (step >> 4)) * (1 + (step & 15) / 16.0); }
int stepOf(double gain) {
    int s = 0;
    while (s < 79 && gainOf(s) + gainOf(s + 1) < 2 * gain) s++;
    return s;
}
// What a white balance gain register does to the dark signal, against 128: in proportion (measured 23 December, lens covered:
// at 255 blue's black is 2.0x at gain 0). At gain 63 it looks like less (1.7x), as the noise is cut off at 0 there.
static double wbScale(int x) { return x <= 0 ? 1 : x / 128.0; }

// The pattern grows with the gain (measured 23 December at 12 gains, within 5 %). The blue boost is more gain (measured the
// same day: 1.75).
double darkShareOf(int step, bool boost) { return gainOf(step) * (boost ? Camera::kBlueBoost : 1) / gainOf(79); }

// At the highest gain, where dark frames are taken, these are full or close to it, so how hot they are isn't known: at 4x they stayed up to 40 codes too
// bright (1 January 2027; some 300 at 2 fps, a handful from 10 fps up).
std::vector<uint32_t> hotPixels(const DarkMaps &m) {
    std::vector<uint32_t> hot;
    for (size_t i = 0; i < m.fixed.size(); i++) if (m.fixed[i] > 150 * 64) hot.push_back((uint32_t)i);
    return hot;
}

void fillHot(uint8_t *p, int w, const std::vector<uint32_t> &hot, size_t &at, uint32_t ready) {
    for (; at < hot.size(); at++) {
        const uint32_t i = hot[at], x = i % w;
        const bool left = x > 1, right = x + 2 < (uint32_t)w;
        if ((right ? i + 2 : i) >= ready) return;
        p[i] = !left ? p[i + 2] : !right ? p[i - 2] : (uint8_t)((p[i - 2] + p[i + 2] + 1) / 2);
    }
}

// Compressed pictures have only a part of the pattern that is in the dark frames, and another part at each frequency: of the fine ones next to nothing.
// What was taken away too much was seen as the pattern the other way round. So the dark frame goes through the same steps. Covered lens, 1 January 2027,
// gain steps 16, 32 and 40 at 135 fps: off by 0.27, 0.51 and 0.71 codes; with all of it taken away by 1.21, 1.40 and 1.32, and with one share for all
// by 1.02, 1.20 and 1.14.
// shortcut: as in the dark; what is bright there has more noise and keeps more of the pattern, which nobody sees in it.
void squeezeDark(int16_t *off, int w, int h, const int black[4], const float steps[2][64], const double noise[2]) {
    static const auto cosines = [] { std::array<std::array<float, 8>, 8> c; for (int i = 0; i < 8; i++) for (int k = 0; k < 8; k++) c[i][k] = (float)(cos(3.14159265358979 * i * (2 * k + 1) / 16) * (i ? 0.5 : 0.35355339)); return c; }();
    auto turn = [](const float in[64], float out[64], bool back) {  // one direction, and the block lies on its side afterwards
        float half[8][8], sum[8][8];  // the first and the last of eight are alike or opposite, so half the work is enough
        for (int k = 0; k < 4; k++) for (int j = 0; j < 8; j++) {
            const float first = in[(back ? 2 * k : k) * 8 + j], last = in[(back ? 2 * k + 1 : 7 - k) * 8 + j];
            half[k][j] = back ? first : first + last, half[k + 4][j] = back ? last : first - last;
        }
        for (int i = 0; i < 8; i++) {
            const float (*h)[8] = back ? half + i / 4 * 4 : half + i % 2 * 4;  // back: the even ones' sums, then the odd ones'
            float c[4];
            for (int k = 0; k < 4; k++) c[k] = back ? cosines[2 * k + i / 4][i % 4] : cosines[i][k];
            for (int j = 0; j < 8; j++) sum[i][j] = c[0] * h[0][j] + c[1] * h[1][j] + c[2] * h[2][j] + c[3] * h[3][j];
        }
        if (back) for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) { const float e = sum[i][j], o = sum[i + 4][j]; half[i][j] = e + o, half[7 - i][j] = e - o; }
        const float (*from)[8] = back ? half : sum;
        for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) out[j * 8 + i] = from[i][j];
    };
    const Squeezed &what = squeezeTable();
    for (int part = 0; part < 2; part++) {  // brightness: every second pixel; the colours share those between
        const float curve = (part ? 2.0f : 1.5f) / 64;  // from Q6 to the picture as it arrives: what fitted best. The curve's slope there is 2.7, but jpegin.h smooths a little
        const int apart = part ? 4 : 2, across = w / (8 * apart) * (part ? 2 : 1);
        float a[64], b[64], times[64], back[64];
        const float *to[64];
        auto load = [&](int by, int i) {
            const int16_t *p = off + (size_t)by * 8 * w + (part ? (i >> 1) * 32 + 1 + (i & 1) * 2 : i * 16);
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) a[y * 8 + x] = (float)(p[y * w + x * apart] - black[(y & 1) * 2 + part]);
            turn(a, b, false), turn(b, a, false);
        };
        for (int k = 0; k < 64; k++) times[k] = 16 * curve / steps[part][k], back[k] = steps[part][k] / curve, to[k] = what.of[(std::min)((int)lround(noise[part] * 64 * curve / steps[part][k] * 8), 32)];
        for (int by = 0; by < h / 8; by++) for (int i = 0; i < across; i++) {
            load(by, i);
            for (int k = 1; k < 64; k++) {  // not the block's mean: black isn't near that one's 0
                const float at = fabsf(a[k]) * times[k];
                if (at < 256) { const int i = (int)at; a[k] = copysignf((to[k][i] + (to[k][i + 1] - to[k][i]) * (at - i)) * back[k], a[k]); }
            }
            turn(a, b, true), turn(b, a, true);
            int16_t *p = off + (size_t)by * 8 * w + (part ? (i >> 1) * 32 + 1 + (i & 1) * 2 : i * 16);
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) p[y * w + x * apart] = (int16_t)(lrintf(a[y * 8 + x]) + black[(y & 1) * 2 + part]);
        }
    }
}

// Integer arithmetic: it runs on the reader thread at a frame start whenever gain, white balance or exposure changed
// (doubles over 307,200 pixels cost about 2 % of a core at 75 fps with auto exposure moving the gain).
void darkOffsetsFor(const DarkMaps &m, uint64_t key, int16_t *off, const float (*steps)[64]) {
    const int g = key & 127, w = m.w, h = m.h, lines = (int)(key >> 32 & 0xFFFF);
    const double sc[4] = {wbScale(key >> 16 & 255), wbScale(key >> 8 & 255), wbScale(key >> 24 & 255), wbScale(key >> 16 & 255)};  // G R / B G
    const double up = (gainOf(g) - 1) / (gainOf(79) - 1);  // the black level, between the lowest and the highest gain
    int A[4], B[4];
    for (int c = 0; c < 4; c++) {
        A[c] = (int)lround((m.black[0][c] + (m.black[1][c] - m.black[0][c]) * up) * sc[c]) - kBlackIn;
        B[c] = (int)lround(sc[c] * darkShareOf(g, c == 2 && (key >> 7 & 1)) * 1024);
    }
    static const int16_t none[640] = {};
    for (int y = 0; y < h; y++) {
        const int c = (y & 1) * 2, a0 = A[c], b0 = B[c], a1 = A[c + 1], b1 = B[c + 1];
        const int16_t *f = m.fixed.empty() ? none : &m.fixed[(size_t)y * w], *s = m.lines ? &m.sliding[(size_t)((y + lines) % m.lines) * w] : none;
        int16_t *o = off + (size_t)y * w;
        for (int x = 0; x < w; x += 2) {
            const int o0 = (((f[x] + s[x]) * b0 + 512) >> 10) + a0, o1 = (((f[x + 1] + s[x + 1]) * b1 + 512) >> 10) + a1;
            o[x] = (int16_t)(o0 > 16384 ? 16384 : o0 < -16384 ? -16384 : o0);  // a full white pixel stays above the range
            o[x + 1] = (int16_t)(o1 > 16384 ? 16384 : o1 < -16384 ? -16384 : o1);
        }
    }
    if (steps) {
        double noise[2];
        for (int t = 0; t < 2; t++) noise[t] = kDarkNoise * gainOf(g) * sqrt((sc[t] * sc[t] + sc[t + 2] * sc[t + 2]) / 2);
        squeezeDark(off, w, h, A, steps, noise);
    }
}

void evenPixelsFor(uint64_t key, EvenPixels &e) {
    const int g = key & 127;
    const double sc[4] = {wbScale(key >> 16 & 255), wbScale(key >> 8 & 255), wbScale(key >> 24 & 255), wbScale(key >> 16 & 255)};  // G R / B G
    for (int c = 0; c < 4; c++) {
        const double times = gainOf(g) * (c == 2 && (key >> 7 & 1) ? Camera::kBlueBoost : 1) * sc[c] / gainOf(kPixelStep);
        e.times[c] = (std::min)((int)lround(times * 2 * 256), 32767);
        for (int i = 0; i < N(e.at[c]); i++) {
            const double light = (i * 16 + 8 - kBlackIn) / 64.0 / times;
            // shortcut: over the last level as at that; there it is a hundredth of the light, which bright pictures hide.
            const double at = light <= 0 ? 0 : light < kPixelLight[0] ? light / kPixelLight[0] : (std::min)(1 + log2(light / kPixelLight[0]), (double)kPixelLevels);
            const int k = (std::min)((int)at, kPixelLevels - 1);
            e.at[c][i] = (uint16_t)(k << 9 | (int)lround((at - k) * 256));
        }
    }
}

void spreadPixels(const std::vector<int8_t> &map, int w, std::vector<int8_t> &by) {
    const int h = w * 3 / 4;
    by.assign((size_t)w * h * (kPixelLevels + 1), 0);
    for (int k = 0; k < kPixelLevels; k++) {
        const int8_t *m = &map[(size_t)k * 640 * 480];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int v = m[(size_t)y * w + x];
                if (w == 320) {  // the mean of four of the sensor's own (tools/binning); this picture starts 8 columns further left, where the map knows nothing
                    const int v0 = y / 2 * 4 + (y & 1), u0 = x / 2 * 4 + (x & 1) * 3 - 8;
                    v = u0 < 0 ? 0 : (int)lround((m[v0 * 640 + u0] + m[v0 * 640 + u0 + 2] + m[(v0 + 2) * 640 + u0] + m[(v0 + 2) * 640 + u0 + 2]) / 4.0);
                }
                by[((size_t)y * w + x) * (kPixelLevels + 1) + k + 1] = (int8_t)v;
            }
    }
}

// Eight 16-bit numbers, put straight into the register: written to memory first, reading them back as one waits for all of them.
template <class F> static inline __m128i eight(F of) {
    __m128i v = _mm_cvtsi32_si128((int)(uint16_t)of(0) | (int)((uint32_t)of(1) << 16));
    v = _mm_insert_epi16(v, of(2), 2), v = _mm_insert_epi16(v, of(3), 3), v = _mm_insert_epi16(v, of(4), 4), v = _mm_insert_epi16(v, of(5), 5);
    return _mm_insert_epi16(_mm_insert_epi16(v, of(6), 6), of(7), 7);
}

void evenPixels(const uint8_t *in, int from, int len, int w, const int16_t *off, const int8_t *by, const EvenPixels &e, uint8_t *out) {
    static const int white = [] { int v = 0; while (Camera::encoded(v) < 255) v++; return v; }();  // full stays full
    const __m128i zero = _mm_setzero_si128(), most = _mm_set1_epi16(16383);
    for (int i = 0; i < len;) {
        const int at = from + i, x = at % w, n = (std::min)(len - i, w - x), row = (at / w & 1) * 2;
        // How bright it is there: the mean of the pixel and the two of its colour on either side, as its own value is noisy and near black
        // that shows (at 4.6 codes of light under 5 of noise 0.45 of the pattern stayed, now 0.23). Mirrored at the ends of the row and of the packet. At an edge it is
        // the mean of both sides; a wrong share of half a code doesn't show there.
        short own[640], room[4 + 640 + 16], *near5 = room + 4, mean[640 + 8];  // in 1/8 codes
        int j = 0;
        for (; j + 8 <= n; j += 8) {
            const __m128i v = _mm_subs_epi16(eight([&](int k) { return gammaTables.lin[in[i + j + k]]; }), _mm_loadu_si128((const __m128i *)(off + at + j)));
            _mm_storeu_si128((__m128i *)(own + j), v), _mm_storeu_si128((__m128i *)(near5 + j), _mm_srli_epi16(_mm_min_epi16(_mm_max_epi16(v, zero), most), 3));
        }
        for (; j < n; j++) own[j] = (short)(std::min)(Camera::linear(in[i + j]) - off[at + j], 32767), near5[j] = (short)((std::min)((std::max)((int)own[j], 0), 16383) >> 3);
        if (n > 8) {
            for (int k = 1; k <= 4; k++) near5[-k] = near5[k], near5[n - 1 + k] = near5[n - 1 - k];
            for (int j = 0; j < n; j += 8) {
                auto get = [&](int k) { return _mm_loadu_si128((const __m128i *)(near5 + j + k)); };
                const __m128i sum = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(get(-4), get(-2)), _mm_add_epi16(get(2), get(4))), get(0));
                _mm_storeu_si128((__m128i *)(mean + j), _mm_mulhi_epi16(sum, _mm_set1_epi16(13107)));  // a fifth
            }
        } else memcpy(mean, near5, n * sizeof *mean);
        // Eight at a time what the loop below does one by one; eyetest compares them.
        const uint16_t *const light[2] = {e.at[row + (x & 1)], e.at[row + (~x & 1)]};
        const __m128i times = _mm_set1_epi32((e.times[row + (x & 1)] & 0xFFFF) | (int)((uint32_t)e.times[row + (~x & 1)] << 16));
        for (j = 0; j + 8 <= n; j += 8, i += 8) {
            const __m128i v = _mm_loadu_si128((const __m128i *)(own + j));
            const int8_t *p = by + (size_t)(at + j) * (kPixelLevels + 1);
            const __m128i q = eight([&](int k) { return light[k & 1][mean[j + k] >> 1]; });
            alignas(16) uint16_t level[8];
            _mm_store_si128((__m128i *)level, _mm_srli_epi16(q, 9));
            const __m128i b = eight([&](int k) { int16_t both; memcpy(&both, p + k * (kPixelLevels + 1) + level[k], 2); return both; });
            const __m128i f = _mm_and_si128(q, _mm_set1_epi16(511)), g = _mm_sub_epi16(_mm_set1_epi16(256), f);
            const __m128i is = _mm_add_epi16(_mm_mullo_epi16(_mm_srai_epi16(_mm_slli_epi16(b, 8), 8), g), _mm_mullo_epi16(_mm_srai_epi16(b, 8), f));  // at most 128 x 256
            const __m128i less = _mm_add_epi16(_mm_mulhi_epi16(is, times), _mm_srli_epi16(_mm_mullo_epi16(is, times), 15));
            const __m128i to = _mm_or_si128(_mm_subs_epi16(v, less), _mm_srli_epi16(_mm_cmpgt_epi16(v, _mm_set1_epi16((short)(white - 1))), 1));
            alignas(16) uint16_t c[8];
            _mm_store_si128((__m128i *)c, _mm_srli_epi16(_mm_min_epi16(_mm_max_epi16(to, zero), most), 2));
            for (int k = 0; k < 8; k++) out[i + k] = gammaTables.enc[c[k]];
        }
        for (; j < n; j++, i++) {
            const int c = row + ((x + j) & 1), v = own[j], q = v >= white ? 0 : e.at[c][mean[j] >> 1], f = q & 511;
            const int8_t *p = by + (size_t)(at + j) * (kPixelLevels + 1) + (q >> 9);
            out[i] = Camera::encoded(v - (((p[0] * (256 - f) + p[1] * f) * e.times[c] + 32768) >> 16));
        }
    }
}

double darkWbScale(int x) { return wbScale(x); }

bool usualRows(DarkMaps &m) {
    for (const UsualRows &u : kUsualRows) {
        if (u.width != m.w || u.fps != m.fps || m.h != m.w * 3 / 4) continue;  // the whole sensor has more rows than the tables
        m.fixed.resize((size_t)m.w * m.h);
        for (int y = 0; y < m.h; y++) std::fill_n(&m.fixed[(size_t)y * m.w], m.w, u.rows[y]);
        return true;
    }
    return false;
}

void Camera::setLed(bool on) { redLight(usb_, on); }
void Camera::regWrite(uint16_t reg, uint8_t val) { bridgeWrite(usb_, reg, val); }
uint8_t Camera::regRead(uint16_t reg) { return bridgeRead(usb_, reg); }

bool Camera::sccbStatus() {
    for (int i = 0; i < 5; i++) {
        uint8_t d = regRead(REG_STATUS);
        if (d == 0x00) return true;
        if (d == 0x04) return false;
    }
    return false;
}

void Camera::sccbWrite(uint8_t reg, uint8_t val) {
    std::lock_guard<std::recursive_mutex> lk(usbLock_);
    regWrite(REG_SUBADDR, reg);
    regWrite(REG_WRITE, val);
    regWrite(REG_OPERATION, OP_WRITE_3);
    sccbStatus();
}

uint8_t Camera::sccbRead(uint8_t reg) {
    std::lock_guard<std::recursive_mutex> lk(usbLock_);
    regWrite(REG_SUBADDR, reg);
    regWrite(REG_OPERATION, OP_WRITE_2);
    sccbStatus();
    regWrite(REG_OPERATION, OP_READ_2);
    sccbStatus();
    return regRead(REG_READ);
}

void Camera::regArray(const uint8_t (*d)[2], int n) {
    for (int i = 0; i < n; i++) regWrite(d[i][0], d[i][1]);
}

void Camera::sccbArray(const uint8_t (*d)[2], int n) {
    for (int i = 0; i < n; i++) {
        if (d[i][0] != 0xff) sccbWrite(d[i][0], d[i][1]);
        else { sccbRead(d[i][1]); sccbWrite(0xff, 0x00); }
    }
}

} // namespace ps3eye
