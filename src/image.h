// From the camera's raw Bayer frame to the picture an app gets: optional removal of mains light bands, temporal noise
// filter, optional lens shading correction, demosaic, brightness/contrast/gamma, saturation/hue/vibrance, mirror/flip, and
// output as RGB24, YUY2, I420 or NV12 (BT.601 limited range for the YUV formats).
// From the noise filter on, everything is in 1/256 codes; the 8 bits of the output are made once, at the end, with dither.
// Works row by row on small line buffers; nothing is allocated per frame.
#pragma once
#include <stdint.h>
#include <math.h>
#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <string.h>
#include <vector>
#include "settings.h"

namespace ps3eye {

enum class Format { RGB24, YUY2, I420, NV12 };
inline int frameBytes(Format f, int w, int h) { return f == Format::RGB24 ? w * h * 3 : f == Format::YUY2 ? w * h * 2 : w * h * 3 / 2; }

// What mains lamps do to a rolling-shutter picture, learned from the frames before and predicted for the next one. Lamps pulse twice a
// mains cycle, some four times as well, and a fluorescent tube on an old ballast also once. Every part of the scene has its own mix of
// lamps, which need not be in step, so each of X x Y areas has its own amounts and phases. They share the mains' phase, and the exposure
// says how much of a pulse is left and where: a longer or shorter one changes nothing that has been learned.
class LampLight {
public:
    static constexpr int X = 16, Y = 12, N = X * Y, S = 60, K = 3;  // S strips of rows, S / Y in each row of areas
    void start(double turn, double perRow, int height);  // mains cycles per frame and per sensor row
    // The coming frame: exposure (rather not sure of it just after a change), frames since the last, and how many that usually is.
    void next(double lines, bool sure, int frames, bool tube, int every = 1);
    void row(int y, double part[X]) const;       // how much brighter (a share) the lamps make row y at the areas' middles
    void frame(const double light[S * X]);       // that frame's light per strip: learn from it
    double amplitude() const;                    // the twice-a-cycle part over the picture, a share of the light (without the exposure's effect)
    double rate() const { return rate_; }        // mains cycles per frame, as tracked
private:
    void at(double y, int k, double &c, double &s) const;
    double turn_ = 0, down_ = 0, phase_ = 0, rate_ = 0, left_[K] = {}, middle_ = 0;  // left_: of each pulse at this exposure
    int h_ = 480;
    bool sure_ = true;
    double re_[K][N], im_[K][N], shown_[K][2][N] = {}, trust_[N];  // shown_: as applied, by how well it has fitted
    double ref_[S * X], spread_[N], out_[N], in_[N], full_[N];
    int seen_[N], age_[S * X];  // frames learned from; frames since the strip's scene last changed
};

// Up to two threads that help with a job, made when they are first needed.
class Crew {
public:
    ~Crew();
    void start(int n, std::function<void(int)> job);  // job(1), job(2) on theirs, soon
    void finish();                                    // none of them is in it any more
private:
    std::function<void(int)> job_;
    std::atomic<bool> open_{false}, quit_{false};
    std::atomic<long> inside_{0};
    HANDLE wake_[2] = {};
    std::vector<std::thread> threads_;
};

class Processor {
public:
    Processor() { set(Settings()); }
    void configure(int w, int h);  // w: a multiple of 16 (rows are written 16 pixels at a time), at most 640
    // Writes only this many rows, from the middle: 640 x 360 is what a 16:9 program wants, 640 x 400 a 16:10 one. Everything still works on the whole picture.
    // From configure() on it is all rows. An even number, and evenly many left out above and below.
    void showRows(int rows) { cut_ = (h_ - rows) / 2; }
    // And only this many columns, from the middle (Camera::kNarrow): a multiple of 32 less than all.
    void showColumns(int columns) { side_ = (w_ - columns) / 2; }
    bool shown() const { return nextPair_ >= h_ - cut_; }  // those rows are done; the frame itself may need more rows()
    void set(const Settings &s);        // thread-safe; takes effect from the next frame
    void setShading(const uint16_t *map);  // kShadeN gains, or nullptr; thread-safe
    // Mains light bands: rows per light cycle (0: off) and lines per frame (incl. blanking); thread-safe.
    void setLight(double periodRows, int frameLines, int fps = 0);
    // A full pixel between two of its colour that are not is an error of the sensor's (see rows()): what it should be. p[-2] and p[2] have to exist.
    static uint8_t lone(const uint8_t *p) { return p[0] == 255 && p[-2] < 240 && p[2] < 240 ? (uint8_t)((p[-2] + p[2] + 1) / 2) : p[0]; }
    // Of the frame about to begin (Camera::live), so call it after Camera::beginFrame. The rest: with two exposures in turn, see merge().
    void setExposure(int lines, int turn = 0, float light = 1, float own = 1, float red = 1, float blue = 1, float asked = 0) { asked_ = asked, wantExposure_ = lines, turn_ = turn, light_ = light, own_ = own, times_[1] = red, times_[2] = blue; }
    void setSqueezed(bool on) { if (on != squeezed_) { squeezed_ = on; for (auto &r : sharedOf_) r[0] = r[1] = on ? 1.7f : 1.0f; } }  // the camera compressed the picture (Camera::squeezed); between frames, as the rest
    // Automatic exposure keeps the sensor's gain at 4x at most: more only lifts the picture and blows out what is bright
    // (measured 23 December). The rest is done here, after the noise filter, from its 16-bit average. From the streaming thread.
    void setLift(double lift);
    // lift times as much light above black, bending over so that white stays white. lut: by raw brightness, in 1/16 codes.
    static void liftCurve(double lift, uint8_t lut[4096]);
    static int helpers;    // how many other threads may help with a picture when its rows pile up (not at 60 fps: then one keeps up)
    static bool shuffles;  // the processor has SSSE3; the tests turn it off to try the way without
    static bool wide;      // and AVX2: rows.inl does 16 pixels at a time
    // Light that a clear leaves behind in a pixel, whatever the exposure (of 16384, gain 1x), by how many times over a whole frame fills it.
    static double leftOver(double times);
    static int blackIn;  // where frames have black (Q6): kBlackIn; tests and old recordings: kBlackOut. Set before setLift.
    // bayer: GRBG, w*h. out: frameBytes(f, w, h). RGB24 rows are bottom-up when bottomUp.
    void process(const uint8_t *bayer, Format f, uint8_t *out, bool bottomUp) { begin(f, out, bottomUp); rows(bayer, h_); }
    // The same in steps while a frame arrives: rows() does what the first `ready` rows of
    // bayer allow and returns true once the frame is done (ready == height).
    // id: counts up by one per camera frame, so that the light's phase is right after frames nobody asked for; 0: not known.
    void begin(Format f, uint8_t *out, bool bottomUp, uint64_t id = 0);
    bool rows(const uint8_t *bayer, int ready);
    float blackUnsure[3] = {};  // how far red's, green's and blue's black may be off, in linear codes: then it is found in the picture, see findBlack. 0: it isn't off. From the thread that calls begin()
    const float (&blackOff() const)[3] { return blackOff_; }
    bool onlySharpening = false;  // the picture is what LumaSharpen adds, 4 times as strong on grey, as its show_sharpen. From the thread that calls begin()
    static void curve(const Settings &s, uint8_t lut[3][256]);  // the picture adjustments for red, green and blue
    // The black and white point in use, found or set (Settings::blackPoint). From the streaming thread.
    static bool toned;  // off: Settings::tone is ignored, for tests that compare whole codes
    void resume(const Kept &k);      // starts from these levels, and forgets the frames before; between frames, on the thread that calls begin()
    void keep(Kept &k) const { k.black = blackAt_, k.white = whiteAt_, k.room = room_, k.top = turn_ ? toneTop_ : 1; }
    // Two exposures take turns and only one of them has been seen yet: not a picture to show.
    bool half() const { return turn_ && !pairs_ && !begun_; }
    // How strong the noise filter is now, as Settings::denoiseStrength has it; 0: off.
    int strength() const { return t_.denoise && stacked_ > 0 ? (std::min)((std::max)((int)lround(100 * log(stacked_ / 2) / log(kMostFrames / 2.0)), 1), 100) : 0; }
    void levels(int &black, int &white) const { black = (int)lround(blackAt_), white = (int)lround(whiteAt_); }
    // How often each brightness occurs (red, green, blue) in the last picture before the adjustments: what the camera gives them.
    const uint32_t (&given() const)[3][256] { return given_; }
    double stacked() const { return t_.denoise ? stacked_ : 0; }  // how many frames the noise filter averages, over the whole last frame
    static constexpr int kFine = 16, kFineN = 255 * kFine + 1;
    static void fineCurve(const Settings &s, uint16_t lut[3][kFineN]);  // the same from 1/16 codes to 1/256 codes

private:
    static constexpr int kMostFrames = 100;  // about 1.6 s at 60 fps: longer than that a faint change would take to come through
    static constexpr double kSigma = 1.25;   // a pixel's noise (standard deviation) for a level of 1 in noise_
    struct Tables {
        uint16_t lut[3][kFineN];  // fineCurve()
        bool plain;            // the curve changes nothing
        bool autoLevels;
        int tone;
        double black, white;   // the levels as set
        int rgb[10];           // saturation/hue in RGB, Q12; then vibrance
        int colour;            // see store()
        bool sharp;            // the sharp demosaic, else bilinear
        int sharpen;           // LumaSharpen: how many rows it needs on either side, 0: off
        short tap[4];          // its strength on what the pixel differs from its 4 neighbours, the 4 across corners, the 4 two away and 4 beside those; Q13
        int most;              // in 1/256 codes
        int yuv[9];            // RGB -> Y'CbCr, Q12
        bool mirror, flip;
        bool denoise;
        int strength;
        bool adapts;           // the frames averaged follow the noise
        bool shading;
        int shadingStrength;
        bool tube;
    };
    // See step(). seen: rows it has taken in; done: rows it has handed on.
    enum { kSteps = 4, kBite = 32, kBehind = 64 };
    struct alignas(64) Step { std::atomic<int> seen{0}, done{0}; std::atomic<bool> busy{false}; } steps_[kSteps];
    std::atomic<long> ticks_{0}, waiting_{0};  // work()'s: changes when a step has moved on; how many wait for that
    int step(int k, const uint8_t *bayer, int ready);
    void work(const uint8_t *bayer, int goal, int who);
    void mergedAll();
    bool starts_ = false;              // this frame is the noise filter's first
    void steadyRowsSse2(const uint8_t *bayer, int to);
    void steadyRowsAvx2(const uint8_t *bayer, int to);
    int steadied_ = 0, frame_ = 0;
    void denoise(const uint8_t *bayer, int from, int to);
    void denoiseSse2(const uint8_t *bayer, int from, int to);
    void denoiseAvx2(const uint8_t *bayer, int from, int to);
    void deband(const uint8_t *bayer, int from, int to);
    void mergeSse2(const uint8_t *bayer, int from, int to);  // whole pairs of rows
    void mergeAvx2(const uint8_t *bayer, int from, int to);  // whole pairs of rows
    void beginMerge(uint64_t id);
    void evenRow(const uint8_t *in, const uint16_t *lut, uint8_t *out, int y, const double *part);  // takes tube_'s part out
    void buildGain();
    void widen(const uint8_t *bayer, int from, int to);
    void shade(int from, int to);
    void line(int y, uint16_t *out);
    void findLevels();                 // at a frame's end, for the next one
    uint32_t given_[3][256] = {}, giving_[3][256] = {};
    int dims_[256] = {}, lows_[256] = {}, highs_[256] = {}, looked_ = 0;  // of every 16th pixel, before the adjustments: its brightness, lowest and highest channel
    double blackAt_ = 0, whiteAt_ = 255;
    uint16_t levelled_[3][kFineN];     // t_.lut behind the levels it found
    void pair(int sy);
    void toGreenSse2(int y);
    void toGreenAvx2(int y);
    template <int> void mixSse2(int, const short *const[2], const short *const[2], const short *, const short *, const short *, const short *);
    template <int> void mixAvx2(int, const short *const[2], const short *const[2], const short *, const short *, const short *, const short *);
    void slopesSse2(int y);
    void slopesAvx2(int y);
    // Per 2 x 2 cell and row (a ring of 8), in 1/16 codes, -1 and w / 2 valid: the green at its red or blue pixel, and that colour less the green. From them
    // products_: what slopes() adds up, of the last row of red and of blue; slope_: how much red and blue change with the green, less 1, Q15.
    std::vector<short> own_g_, own_d_, slope_[2];
    // Grain left in what the demosaic gets, in codes; 2 where that isn't known. Its slopes are pulled to 1 by the square of it, within these
    // limits: 0.1 dB better than the same for all, and 2 % less error at edges (little grain) or in colours (much), at no cost.
    double grain_ = 2;
    int pull(int least) const { return (int)(std::min)((std::max)(least * grain_ * grain_, 400.0), 1600.0); }  // square codes
    std::vector<int> products_[2];
    std::vector<uint16_t> lumas_;      // LumaSharpen: the last 8 rows' brightness in 1/32 codes, padded
    void yuvSse2(const uint16_t *l, int oy);
    void yuvAvx2(const uint16_t *l, int oy);
    void sharpenSse2(int y, uint16_t *row) const;
    void sharpenAvx2(int y, uint16_t *row) const;
    int lined_ = 0;                    // rows through line(), in a ring of 8 in lines_
    int greened_ = 0, padded_ = 0;     // rows through toGreen(); and in bayer_
    std::vector<short> bayer_, work_, bends_;  // toGreen(): the last 8 rows in 1/8 codes, padded; and see there

    double lift_ = 0;  // 0: setLift not called yet
    int steep_[256] = {};  // raw codes by which a pixel changes per unit of its light's relative change, Q8; the changes are small (a tenth), so straight
    uint16_t liftLut_[kFineN + 1];     // by brightness in 1/16 codes, to 1/256 codes
    uint16_t lifted_[2][2][kFineN + 1];  // the same by Bayer position, with what averaging made too dark and black's own error put right
    float liftedFor_[2][2][9] = {};    // the noise and that error it was worked out for
    bool relift_ = true;               // liftLut_ is new
    void findLifted(bool averaged);
    void liftRow(const uint16_t *in, uint16_t *out, int w, int y) const;  // pixels of row y in 1/256 codes, between the steps in a straight line
    // See findBlack: the light of 20 x 15 cells of the picture by colour, over about a second; and how far black is off (linear codes)
    struct Dim { uint32_t sum[3]; float mean[3]; } dims20_[300] = {};
    int dimRows_ = 0, dimFrames_ = 0;
    float blackOff_[3] = {};
    void addDims(const uint8_t *bayer, int from, int to);
    void findBlack();
    int widened_ = 0;                  // rows done by widen()
    uint8_t from_[256];                // the brightness that was lifted to this one, and how much steeper it became
    float steeper_[256];
    int w_ = 0, h_ = 0, cut_ = 0, side_ = 0;
    std::mutex lock_;
    Tables wanted_ = {}, t_ = {};      // t_: this frame's snapshot of wanted_
    Format f_ = Format::RGB24;
    uint8_t *out_ = nullptr;
    bool bottomUp_ = false;
    int denoised_ = 0, shaded_ = 0, nextPair_ = 0;  // progress through the current frame
    uint16_t map_[kShadeN];            // calibration grid (under lock_)
    bool haveMap_ = false, mapChanged_ = false;
    int gainStrength_ = -1;            // strength gain_ was built for
    std::vector<uint16_t> gain_;       // lens shading gain per pixel, Q12 (only while it is on)
    // By Bayer position (row & 1, column & 1) and brightness in 8 steps: white balance can leave blue three times as noisy as
    // green, and the sensor's gamma makes dark parts up to five times as noisy as bright ones. With one level for all, that
    // noise passed for motion.
    uint8_t keepLut_[2][2][8][256];
    int keepTop_ = 0;                  // keepLut_[..][0]: how much a still pixel keeps
    uint32_t hist_[2][2][8][256];
    bool fresh_ = true;                // noise filter state must be (re)started
    float noise_[2][2][8];             // noise levels found in the last frame, 8-bit codes
    void measureNoise();
    // Colour noise: red and blue as differences to the green around them, averaged over neighbours that are alike.
    // cell_: 8 rows (a ring) of 2 x 2 Bayer cells in 5 planes each for red and blue; see colour().
    void colourSse2(int ready);
    void colourAvx2(int ready);
    void patchesSse2(const uint8_t *bayer, int ready);
    void patchesAvx2(const uint8_t *bayer, int ready);
    enum { kYoung = 96 };               // up to 12 frames, in eighths: how old an average is helped by patches()
    int split_ = 0, calmed_ = 0;       // rows of cells in planes_; rows through patches()
    std::vector<uint8_t> planes_;      // the frame, each of the four colours of a cell a row of its own, and two of what the other green is there
    std::vector<uint16_t> near_;       // for each place searched, 4 rows of cells (a ring): how much three of them in a row differ from those there
    int nearAt_[4][20];                // which row of cells is there, by 16 cells
    uint16_t patchNoise_[256], patchScale_[256], patchGrain_[256];  // by brightness: the difference that is noise; what makes the rest 256 where it is too much; how far the two greens may be apart by chance, 8.8
    int coloured_ = 0, cells_ = 0;     // rows done; rows of cells read
    short alikeG_[256], alikeC_[2][256];  // how much two neighbours' green (Q0) and difference to green (Q3) may differ
    std::vector<short> cell_;
    std::vector<uint8_t> steady_;      // the frame with its rows' offsets taken off
    std::vector<uint16_t> state_;      // noise filter: running average per Bayer pixel, 8.8
    std::vector<uint16_t> age_;        // how many frames that average is worth, in eighths: how sure it is
    float most_[2][2][8];              // up to this many (kMostFrames), by brightness: see begin()
    double stacked_ = 0;               // that, over the whole last frame
    std::vector<short> drift_;         // the mean difference of the 5 x 5 pixels around, over the last frames: a faint change adds up
    std::vector<short> off_;           // the last 8 rows' differences to that average, in 1/16 codes, before it was updated
    int offRows_ = 0;                  // rows of them done this frame
    float pooled_[2][2][8];            // from a 5 x 5 sum of them to the scale of the pixel's own noise
    // In a compressed picture neighbours share part of their noise, so the sums have up to 3.3 times as much of it (measured 1 January, two
    // cameras): it passed for motion and the averages never got old. How many times, by Bayer position; 1 without compression.
    bool squeezed_ = false;
    float sharedOf_[2][2] = {{1, 1}, {1, 1}};
    uint32_t sharing_[2][2][256] = {};
    float ageScale_[kMostFrames * 8 + 1];  // how much smaller a pixel's difference to an average of this age counts
    std::vector<uint16_t> filtered_;   // the Bayer frame after the noise filter, lift and shading, 8.8, w*h
    std::vector<uint16_t> placed_;     // 320 x 240: the same with every colour in its place, and before that moved along the rows only
    const uint16_t *mosaic() const { return w_ == 320 ? placed_.data() : filtered_.data(); }
    void place(int ready);
    int acrossed_ = 0, placedRows_ = 0;
    std::vector<uint16_t> pad_;        // up to 8 Bayer rows, padded on each side
    std::vector<uint16_t> lines_;      // output rows, each its blue, green and red, 8.8: 2, and with LumaSharpen a ring of 8 more
    std::vector<int32_t> diff_;        // one row of differences to the (clamped) history
    std::vector<int32_t> hist8_, spat_;  // one row: clamped history (8.8), spatial estimate (8.8)

    // Light bands. Each frame is corrected with the light LampLight predicts, so rows can still be processed as they arrive.
    double lightPeriod_ = 0, wantPeriod_ = 0;  // rows per light cycle; wantPeriod_ under lock_
    int frameLines_ = 510, wantLines_ = 510, wantFps_ = 0;
    bool early_ = false;               // 640 pixels wide at 120 fps: single pixels are full from code 135 on
    std::vector<uint8_t> mended_;      // the frame without them
    int mendedRows_ = 0;
    int wantExposure_ = 0, exposure_[2] = {};
    bool banding_ = false;
    int debanded_ = 0;                 // rows of this frame corrected
    LampLight lamps_[2];               // with two exposures in turn the short ones have theirs: each sees the same phases again and again
    std::vector<double> strips_;       // this frame's green light per strip
    std::vector<uint8_t> clean_;       // corrected frame, w*h
    uint64_t id_ = 0, lastId_[2] = {}; // this frame's, and that of the last measured one

    // Two exposures in turn, see merge(). Light is above black, in 1/16 codes, with what the picture as a whole is to look like as the measure.
    static constexpr int kLevels = 60, kLightBlack = 256, kWhite = 3840, kMostLight = 8 * kWhite - 512;
    int turn_ = 0;                     // Camera::Turn
    float light_ = 1, own_ = 1, times_[3] = {1, 1, 1}, asked_ = 0;  // Camera::Live's light, own, green, red and blue times, and asked(); 0: unknown
    int merged_ = 0;                   // rows done
    struct Seen { std::vector<int16_t> light; uint64_t id = 0; float is = 0, counts = 1, asked = 0; int16_t fade = 0, full = 0; int rows = 0; bool whole = false; } seen_[2];  // the last long frame and the last short one; whole: every row has been there; is: Live::light, 0: none; counts: 1 / its noise squared
    bool pairs_ = false;               // the other one is there
    bool begun_ = false;               // it was, since the mode began
    float keptTop_ = 1;                // what toneTop_ starts from
    int16_t here_[3][256];             // this frame's codes to light, for green, red and blue
    int16_t emptied_[256];             // the darker one's codes to linear light, black 0, without what was left over from the frame before
    int emptiedFor_[2] = {};           // the rows of both that was made for
    float emptiedOwn_ = 0;
    void rebuild(const uint8_t *upper, const uint8_t *lower, int16_t *up, int16_t *low);  // a cell where something is blown out
    float tint_[3] = {1, 1, 1};        // the colour of what is bright but not blown out, against green
    double tints_[3];                  // its sums in this frame
    int tinted_ = 0;                   // of how many cells
    std::vector<uint16_t> tone_;       // light to raw codes, 8.8
    float toneTop_ = 1;                // the light, in times white, that comes out as white
    float brightest_ = 1;              // in the last short frame, likewise
    float room_ = 0.35f, roomed_ = 0;  // over the base's brightest part, for what is brighter than its surroundings; as tone_ has it
    // Bright parts are made darker as a whole and keep their detail, see even(). By blocks of w_ / 80 pixels: the sums of this frame's
    // logarithms of light and of their squares, and from the last frames the base, a straight line of the logarithm.
    static constexpr float kEvenFrom = 0.2f * kWhite;
    float squeeze_ = 1, evenTop_ = 1;  // how much of the base's range over kEvenFrom is left; toneTop_ after that
    std::vector<float> logs_, squares_, baseBy_, baseAt_;
    bool based_ = false;
    void evenSse2(int16_t *upper, int16_t *lower, int y);  // two rows
    void evenAvx2(int16_t *upper, int16_t *lower, int y);  // two rows
    void findBase();
    int above_[72] = {}, cellsSeen_ = 0;        // cells of the short frame up to 1, 1.1, 1.2 .. 8 times white and over; and all that were looked at
    float quiet_[kLevels];             // by brightness: what a quarter of the cells differ less than, between the two
    float per_[kLevels];               // from that, for this frame
    float black_[2][2] = {};           // by Bayer position: added to the short one's light, as its black is up to 5 codes off the long one's
    int blackKnown_ = 0;               // short frames it was learnt from; anew when their gain is another
    float blackOwn_ = 0;               // that gain
    int darker_[2][2], darks_;         // where both are dark, in this frame: how much brighter the long one is, summed over how many pixels
    std::vector<uint8_t> both_;        // the merged frame
    struct Between { int i; float f; } between_[320];  // where a cell is among the 80 blocks' centres
    Crew crew_;                        // last, so that it goes first
public:
    const LampLight &lamps() const { return lamps_[0]; }
};

// Averages raw frames of an evenly lit white surface into a shading calibration: per Bayer
// phase and cell, the gain that brings the cell to the level of the picture's centre.
class ShadingCalibrator {
public:
    static constexpr int kFrames = 16;
    void reset() { memset(this, 0, sizeof *this); }
    void add(const uint8_t *bayer, int w, int h);
    int frames() const { return frames_; }
    int finish(uint16_t map[kShadeN]) const;  // kCalDone, kCalTooBright or kCalTooDark
private:
    uint64_t sum_[kShadeN];
    uint32_t n_[kShadeN];
    uint64_t clipped_, total_;
    int frames_;
};

constexpr int kBlack = 4;  // raw black level: the shortest exposure gives p1 3, median 8 in room light

} // namespace ps3eye
