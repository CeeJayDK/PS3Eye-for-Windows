#include "image.h"
#include "bluenoise.h"
#include "ps3eye.h"
#include <avrt.h>
#include <intrin.h>
#include <assert.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <array>
#pragma comment(lib, "synchronization.lib")  // WaitOnAddress
#pragma comment(lib, "avrt.lib")

namespace ps3eye {

static const int kSlope[8] = {51, 44, 38, 23, 15, 11, 9, 8};  // the sensor's gamma curve by raw brightness: codes per code of light, Q4
static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// The picture's last step, from 1/256 codes to whole ones, with blue noise: a tone between two codes becomes a mix of both, so
// steepened tones leave no gaps; a whole code stays that code. Green has it upside down, which halves the change in brightness.
// CeeJay judged it by eye (tools/dither) best of seven, his own lattice next; on a CPU it costs no more than that one.
static const __m128i kFlip = _mm_set1_epi16(-32768);  // unsigned 16 bits to signed and back

// Eight numbers out of a table of eight, in one instruction where the processor has it (SSSE3, nearly all since 2006; AMD's from 2011).
static bool canShuffle() { int r[4]; __cpuid(r, 1); return (r[2] >> 9 & 1) != 0; }
bool Processor::shuffles = canShuffle();
// Sixteen at a time where the processor and Windows have AVX2 (Intel since 2013, AMD since 2015, but not their cheapest).
static bool canWide() {
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    if (!(r[2] >> 27 & 1) || (_xgetbv(0) & 6) != 6) return false;  // Windows keeps the wide registers when it switches programs
    __cpuidex(r, 7, 0);
    return (r[1] >> 5 & 1) != 0;
}
struct Bins { __m128i at; alignas(16) uint16_t n[8]; };
static inline Bins binsOf(__m128i n) {
    Bins b;
    if (Processor::shuffles) b.at = _mm_add_epi16(_mm_mullo_epi16(n, _mm_set1_epi16(0x0202)), _mm_set1_epi16(0x0100));
    else b.at = n, _mm_store_si128((__m128i *)b.n, n);
    return b;
}
static inline __m128i from8(const short *t, const Bins &b) {
    if (Processor::shuffles) return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)t), b.at);
    return _mm_setr_epi16(t[b.n[0]], t[b.n[1]], t[b.n[2]], t[b.n[3]], t[b.n[4]], t[b.n[5]], t[b.n[6]], t[b.n[7]]);
}
// Even columns from the first table, odd ones from the second.
static inline __m128i from8(const short t[2][8], const Bins &b) {
    const __m128i odd = _mm_set1_epi32((int)0xFFFF0000);
    return _mm_or_si128(_mm_andnot_si128(odd, from8(t[0], b)), _mm_and_si128(odd, from8(t[1], b)));
}
struct Halves {  // two such tables of floats, as their lower and upper 16 bits
    short lo[2][8], hi[2][8];
    explicit Halves(const float t[2][8]) {
        for (int i = 0; i < 16; i++) { uint32_t v; memcpy(&v, &t[i >> 3][i & 7], 4); lo[i >> 3][i & 7] = (short)v, hi[i >> 3][i & 7] = (short)(v >> 16); }
    }
    void get(const Bins &b, __m128 out[2]) const {
        const __m128i l = from8(lo, b), h = from8(hi, b);
        out[0] = _mm_castsi128_ps(_mm_unpacklo_epi16(l, h)), out[1] = _mm_castsi128_ps(_mm_unpackhi_epi16(l, h));
    }
};
static inline __m128i clampPack(__m128i a, __m128i b) {  // two times four to 0-65280
    const __m128i half = _mm_set1_epi32(32768);
    return _mm_xor_si128(_mm_min_epi16(_mm_packs_epi32(_mm_sub_epi32(a, half), _mm_sub_epi32(b, half)), _mm_set1_epi16(32512)), kFlip);
}
static inline __m128i pick(__m128i m, __m128i a, __m128i b) { return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b)); }  // m ? a : b
static inline __m128i load8(const void *p) { return _mm_loadu_si128((const __m128i *)p); }

void Processor::configure(int w, int h) {
    assert(w % 64 == 0 && w <= 640 && h >= 8);  // rows.inl reads and writes that many at a time
    w_ = w, h_ = h, cut_ = side_ = 0;
    dimFrames_ = 0, std::fill(blackOff_, blackOff_ + 3, 0.0f);
    if (!lift_) setLift(1);
    state_.clear(), state_.shrink_to_fit(), age_.clear(), age_.shrink_to_fit(), drift_.clear(), drift_.shrink_to_fit();  // the noise filter's and shading's memory comes when switched on
    filtered_.clear(), filtered_.shrink_to_fit(), planes_.clear(), planes_.shrink_to_fit(), near_.clear(), near_.shrink_to_fit();
    gain_.clear(), gain_.shrink_to_fit();
    pad_.assign((size_t)(w + 2) * 3, 0);
    bayer_.assign((size_t)(w + 32) * 8, 0), work_.assign((size_t)(w + 32) * 9, 0), bends_.assign((size_t)(w + 32) * 3, 0);
    lines_.assign((size_t)w * 3 * 10, 0), lumas_.assign((size_t)(w + 16) * 8, 0);
    own_g_.assign((size_t)(w / 2 + 16) * 8, 0), own_d_ = own_g_;
    for (int i = 0; i < 2; i++) slope_[i].assign(w / 2 + 16, 0), products_[i].assign((size_t)(w / 2 + 16) * 2, 0);
    diff_.assign(w + 8, 0);
    hist8_.assign(w, 0), spat_.assign(w, 0);
    clean_.clear(), clean_.shrink_to_fit();
    lightPeriod_ = 0;  // restarts the band estimate
    both_.clear(), both_.shrink_to_fit();
    for (Seen &v : seen_) v.light.clear(), v.light.shrink_to_fit(), v.is = 0, v.whole = false;
    std::lock_guard<std::mutex> lk(lock_);
    fresh_ = true;
}

static void mul3(const double a[9], const double b[9], double out[9]) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) out[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
}

// The same formulas as MonitorMage (adjustments.h): midtone gamma, shadows and highlights (which are contrast too),
// then warmth and tint as channel gains in light, the largest one 1 so that nothing clips; and brightness as an offset.
void Processor::fineCurve(const Settings &s, uint16_t lut[3][kFineN]) {
    const double w = s.warmth / 100.0, t = -s.tint / 100.0;  // tint here: over 0 greener
    double gain[3] = {exp2(w + t / 2), exp2(-t), exp2(-w + t / 2)};
    const double top = (std::max)(gain[0], (std::max)(gain[1], gain[2]));
    for (int i = 0; i < kFineN; i++) {
        double v = i / (double)(kFineN - 1);
        if (s.adjust) {
            if (s.gamma != 100) v = pow(v, 100.0 / s.gamma);
            // Over 50 the curve would turn back on itself, so the rest is a second round, in the same proportion: that keeps the pivot.
            const double sh = s.shadows / 100.0, hi = s.highlights / 100.0, first = 0.5 / (std::max)(0.5, (std::max)(fabs(sh), fabs(hi)));
            for (double part : {first, 1 - first}) v += 1.8 * part * (sh * v * (1 - v) * (1 - v) * (1 - v) + hi * v * v * v * (1 - v));
        }
        const bool colour = s.adjust && (s.warmth || s.tint);
        const double light = !colour ? 0 : v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
        for (int c = 0; c < 3; c++) {
            const double l = light * gain[c] / top, x = !colour ? v : l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1 / 2.4) - 0.055;
            const double o = (x * 255 + (s.adjust ? s.brightness * 0.64 : 0)) * 256;
            lut[c][i] = (uint16_t)lround((std::min)((std::max)(o, 0.0), 65280.0));
        }
    }
}

// What other cameras make of the tones that the sensor's curve gives, both with middle grey at 118: the mean of a Canon 5D Mark II and
// 6D, a Nikon (darktable's base curves, measured) and Adobe's standard curve. The sensor's own is flatter around grey and its black is
// a grey of 8, which looks washed out. Theirs go on for a stop over our white; ours has to be at the top there.
bool Processor::toned = true;
static const struct Theirs {
    double of[Processor::kFineN + 1];  // for each 1/16 code
    Theirs() {
        const int n = 12;
        const double in[n] = {0, 8.6, 13, 18, 26, 43, 74, 118, 163, 190, 222, 255}, to[n] = {0, 2.5, 7, 13, 22, 41, 71, 118, 172, 200, 228, 255};
        auto rise = [&](int k) { return (to[k + 1] - to[k]) / (in[k + 1] - in[k]); };
        auto slope = [&](int k) { return k == 0 ? rise(0) : k == n - 1 ? rise(n - 2) : 2 * rise(k - 1) * rise(k) / (rise(k - 1) + rise(k)); };  // smooth, and never turns back
        for (int i = 0, k = 0; i <= Processor::kFineN; i++) {
            const double code = (std::min)(i / (double)Processor::kFine, 255.0);
            while (k < n - 2 && code >= in[k + 1]) k++;
            const double h = in[k + 1] - in[k], t = (code - in[k]) / h, u = 1 - t;
            of[i] = (1 + 2 * t) * u * u * to[k] + t * u * u * h * slope(k) + t * t * (3 - 2 * t) * to[k + 1] - t * t * u * h * slope(k + 1);
        }
    }
} theirs;
static double tone(double code, int percent) {
    const double at = code * Processor::kFine;
    const int i = (int)at;
    return (std::max)(code + percent / 100.0 * (theirs.of[i] + (theirs.of[i + 1] - theirs.of[i]) * (at - i) - code), 0.0);
}

// Puts the tone curve (Settings::tone) and then levels before a curve: `black` and everything under it comes out as 0 does, `white` and
// over as 255 does.
static void level(const uint16_t in[3][Processor::kFineN], int percent, double black, double white, uint16_t out[3][Processor::kFineN]) {
    if (!Processor::toned) percent = 0;
    const double most = Processor::kFineN - 1, low = tone(black, percent), scale = most / (tone(white, percent) - low);
    for (int i = 0; i < Processor::kFineN; i++) {
        const double at = (std::min)((std::max)((tone(i / (double)Processor::kFine, percent) - low) * scale, 0.0), most);
        const int k = (std::min)((int)at, Processor::kFineN - 2);
        for (int c = 0; c < 3; c++) out[c][i] = (uint16_t)(in[c][k] + (in[c][k + 1] - in[c][k]) * (at - k) + 0.5);
    }
}

// Automatic levels: the darkest 0.1 % of the picture, by brightness, goes to black, and the brightest 0.1 %, by any channel, to white.
// A strong colour has hardly any of one channel, however bright it is, so by the lowest channel black would never move; but no more than
// 2 % of the pixels may lose what they have of it. A picture that fills the range already is left alone. Up slowly, as a picture that
// breathes is worse than a flat one; back fast, when something darker or brighter comes in. Contrast is raised 2.5 times at most, or a
// bare wall would be all grain.
// shortcut: the speed is per frame, so at 15 fps it takes four times as long as at 60; use the time if that is ever a bother.
void Processor::findLevels() {
    if (!looked_) return;
    memcpy(given_, giving_, sizeof given_), memset(giving_, 0, sizeof giving_);
    int lo = 0, weak = 0, hi = 255;
    for (int n = dims_[0]; lo < 255 && n * 1000 <= looked_;) n += dims_[++lo];
    for (int n = lows_[0]; weak < 255 && n * 50 <= looked_;) n += lows_[++weak];
    lo = (std::min)(lo, weak);
    for (int n = highs_[255]; hi > 0 && n * 1000 <= looked_;) n += highs_[--hi];
    // Two exposures: the room over the base is as much as its details take, so that the brightest parts come close to white.
    if (turn_ && toneTop_ > 1.02f) room_ = (std::min)((std::max)(room_ + (hi < 246 ? -0.004f : hi > 252 ? 0.004f : 0), -0.15f), 0.35f);
    looked_ = 0, memset(dims_, 0, sizeof dims_), memset(lows_, 0, sizeof lows_), memset(highs_, 0, sizeof highs_);
    if (!t_.autoLevels) return;
    double black = lo, white = hi >= 254 ? 255 : hi + 1;
    if (const double more = 255 / 2.5 - (white - black); more > 0) {  // the room that is left goes to both ends as the picture had it
        const double under = black / (black + 255 - white);
        black -= more * under, white += more * (1 - under);
    }
    black = (std::min)(black, 120.0), white = (std::max)(white, 135.0);  // the sliders' ends
    blackAt_ += (black - blackAt_) * (black < blackAt_ ? 0.1 : 0.02), whiteAt_ += (white - whiteAt_) * (white > whiteAt_ ? 0.1 : 0.02);
}

void Processor::curve(const Settings &s, uint8_t lut[3][256]) {
    std::vector<uint16_t> own(3 * kFineN), fine(3 * kFineN);
    fineCurve(s, (uint16_t (*)[kFineN])own.data());
    level((uint16_t (*)[kFineN])own.data(), s.adjust ? s.tone : 0, s.adjust ? s.blackPoint : 0, s.adjust ? s.whitePoint : 255, (uint16_t (*)[kFineN])fine.data());
    for (int c = 0; c < 3; c++) for (int i = 0; i < 256; i++) lut[c][i] = (uint8_t)((fine[c * kFineN + i * kFine] + 128) >> 8);
}

void Processor::resume(const Kept &k) {
    blackAt_ = k.black, whiteAt_ = k.white, room_ = (float)k.room, keptTop_ = (float)k.top, begun_ = false;
    looked_ = 0, memset(dims_, 0, sizeof dims_), memset(lows_, 0, sizeof lows_), memset(highs_, 0, sizeof highs_), memset(giving_, 0, sizeof giving_);
    const int cut = cut_, side = side_;
    if (w_) configure(w_, h_), cut_ = cut, side_ = side;
}

void Processor::set(const Settings &s) {
    static thread_local Tables t;  // 24 KB
    t.autoLevels = s.adjust && s.autoLevels;
    t.tone = s.adjust ? s.tone : 0, t.black = s.adjust ? s.blackPoint : 0, t.white = s.adjust ? s.whitePoint : 255;
    fineCurve(s, t.lut);
    if (!t.autoLevels) {
        static thread_local uint16_t own[3][kFineN];
        memcpy(own, t.lut, sizeof own);
        level(own, t.tone, t.black, t.white, t.lut);
    }
    t.plain = !t.autoLevels;
    for (int c = 0; c < 3; c++) for (int i = 0; i < kFineN && t.plain; i++) t.plain = t.lut[c][i] == i * 256 / kFine;

    // Saturation and hue act on the colour-difference part (BT.601 weights).
    double sat = s.adjust ? s.saturation / 100.0 : 1, h = s.adjust ? s.hue * 3.14159265358979 / 180 : 0, cs = cos(h) * sat, sn = sin(h) * sat;
    const double toYuv[9] = {0.299, 0.587, 0.114, -0.168736, -0.331264, 0.5, 0.5, -0.418688, -0.081312};
    const double toRgb[9] = {1, 0, 1.402, 1, -0.344136, -0.714136, 1, 1.772, 0};
    const double adj[9] = {1, 0, 0, 0, cs, -sn, 0, sn, cs};
    double m[9], rgb[9];
    mul3(adj, toYuv, m);
    mul3(toRgb, m, rgb);
    t.rgb[9] = s.adjust ? s.vibrance * 4096 / 100 : 0;
    t.colour = t.rgb[9] ? 2 : s.adjust && (s.saturation != 100 || s.hue != 0) ? 1 : 0;
    const double range[3] = {219 / 255.0, 224 / 255.0, 224 / 255.0};  // limited range
    for (int i = 0; i < 9; i++) {
        t.rgb[i] = (int)lround(rgb[i] * 4096);
        t.yuv[i] = (int)lround(toYuv[i] * range[i / 3] * 4096);  // line() has done saturation and hue
    }
    for (int r = 0; r < 3; r++) t.rgb[r * 4] += 4096 - t.rgb[r * 3] - t.rgb[r * 3 + 1] - t.rgb[r * 3 + 2];  // grey stays exactly grey
    for (int r = 1; r < 3; r++) t.yuv[r * 3 + 1] = -t.yuv[r * 3] - t.yuv[r * 3 + 2];
    t.mirror = s.mirror != 0, t.flip = s.flip != 0;
    t.sharp = s.demosaic != 0;
    // The weights of LumaSharpen's patterns (SweetFX), which it has the graphics card sample between pixels. Each times 8 / 4 (from 1/32 codes to
    // 1/256, over its four samples) and the pattern's own strength.
    static const double kTaps[4][4] = {{}, {1, 0.5, 0, 0}, {0.96 * 0.51, 0.64 * 0.51, 0.24 * 0.51, 0.16 * 0.51}, {0.666, 0.666, 0, 0}};
    t.sharpen = !s.sharpen || !s.adjust ? 0 : s.sharpen == 2 ? 2 : 1, t.most = s.sharpLimit * 255 * 256 / 1000;
    for (int i = 0; i < 4; i++) t.tap[i] = (short)lround(kTaps[s.sharpen][i] * s.sharpness / 100.0 * 8192);

    t.denoise = s.denoise != 0 && !s.lowLatency;
    t.adapts = s.denoiseAuto != 0, t.strength = t.adapts ? 100 : s.denoiseStrength;
    t.shading = s.shading != 0 && s.shadingStrength > 0;
    t.shadingStrength = s.shadingStrength;
    t.tube = s.flickerTube != 0;
    std::lock_guard<std::mutex> lk(lock_);
    if (t.denoise && !wanted_.denoise) fresh_ = true;
    wanted_ = t;
}

void Processor::setLight(double periodRows, int frameLines, int fps) {
    std::lock_guard<std::mutex> lk(lock_);
    wantPeriod_ = periodRows, wantLines_ = frameLines, wantFps_ = fps;
}

int Processor::blackIn = kBlackIn;
static double liftedCode(double lift, double code) {
    const double black = Processor::blackIn / 64.0, out = kBlackOut / 64.0, top = 256 - black;
    auto lin = [](int c) { return c >= 255 ? 256.0 : Camera::linear((uint8_t)c) / 64.0; };
    const int i = (int)code;
    const double part = code - i, u = lin(i) * (1 - part) + lin(i + 1) * part - black, x = u > 0 ? u / top : 0;
    return Camera::encodedAt(out + (256 - out) / top * lift * u / pow(1 + (pow(lift, 1.4) - 1) * pow(x, 1.4), 1 / 1.4));
}

void Processor::liftCurve(double lift, uint8_t lut[4096]) {
    for (int i = 0; i < 4096; i++) lut[i] = (uint8_t)lround(liftedCode(lift, i / 16.0));
}

void Processor::setLift(double lift) {
    if (lift == lift_) return;
    lift_ = lift;
    for (int v = 0; v < 255; v++) {
        const int a = (std::max)(v - 2, 0), b = (std::min)(v + 2, 254);
        steep_[v] = (int)lround(256.0 * (Camera::linear((uint8_t)v) - blackIn) * (b - a) / (std::max)(Camera::linear((uint8_t)b) - Camera::linear((uint8_t)a), 1));
        steep_[v] = (std::min)((std::max)(steep_[v], -32768), 32767);
    }
    for (int i = 0; i < kFineN; i++) liftLut_[i] = (uint16_t)lround(liftedCode(lift, i / 16.0) * 256);
    liftLut_[kFineN] = liftLut_[kFineN - 1], relift_ = true;
    for (int i = 0, k = 0; i < 256; i++) {
        while (k < kFineN - 1 && liftLut_[k] < i * 256 - 128) k++;
        const int a = (std::max)(k - 64, 0), b = (std::min)(k + 64, kFineN - 1);
        from_[i] = (uint8_t)(k >> 4), steeper_[i] = (liftLut_[b] - liftLut_[a]) / 16.0f / (b - a);
    }
}

void Processor::liftRow(const uint16_t *in, uint16_t *out, int w, int y) const {
    const uint16_t *const even = lifted_[y & 1][0], *const odd = lifted_[y & 1][1];
    for (int x = 0; x < w; x += 8) {
        const __m128i v = load8(in + x), f = _mm_and_si128(v, _mm_set1_epi16(15)), g = _mm_sub_epi16(_mm_set1_epi16(16), f);
        alignas(16) uint16_t i[8];
        _mm_store_si128((__m128i *)i, _mm_srli_epi16(v, 4));
        auto two = [&](int k) { int p; memcpy(&p, (k & 1 ? odd : even) + i[k], 4); return _mm_cvtsi32_si128(p); };  // this step and the next
        auto four = [&](int k) { return _mm_xor_si128(_mm_unpacklo_epi64(_mm_unpacklo_epi32(two(k), two(k + 1)), _mm_unpacklo_epi32(two(k + 2), two(k + 3))), kFlip); };
        const __m128i a = _mm_srai_epi32(_mm_madd_epi16(four(0), _mm_unpacklo_epi16(g, f)), 4), b = _mm_srai_epi32(_mm_madd_epi16(four(4), _mm_unpackhi_epi16(g, f)), 4);
        _mm_storeu_si128((__m128i *)(out + x), _mm_xor_si128(_mm_packs_epi32(a, b), kFlip));
    }
}

static constexpr double kTurn = 2 * 3.14159265358979;

static constexpr double kShare = 0.02, kStep = 0.02, kFaint = 0.1;  // tuned with a hand waved under a tube and an LED, 60 to 90 fps
static const int kPulses[LampLight::K] = {1, 2, 4};  // a mains cycle

void LampLight::start(double turn, double perRow, int height) {
    turn_ = rate_ = turn, down_ = perRow, h_ = height, phase_ = 0;
    std::fill(seen_, seen_ + N, 0);
    std::fill(&re_[0][0], &re_[0][0] + K * N, 0.0), std::fill(&im_[0][0], &im_[0][0] + K * N, 0.0);
    std::fill(&shown_[0][0][0], &shown_[0][0][0] + K * 2 * N, 0.0);
    for (int a = 0; a < N; a++) in_[a] = full_[a] = out_[a] = trust_[a] = 0, spread_[a] = 1e-3;
}

void LampLight::next(double lines, bool sure, int frames, bool tube, int every) {
    phase_ += frames * rate_, phase_ -= floor(phase_);
    sure_ = sure, middle_ = lines / 2;
    for (int k = 0; k < K; k++) {
        const double x = kTurn / 2 * kPulses[k] * lines * down_, moves = turn_ * every * kPulses[k];
        // What stands still from frame to frame can't be told from the scene.
        left_[k] = (k == 0 && !tube) || fabs(moves - floor(moves + 0.5)) < 0.05 ? 0 : x > 1e-6 ? sin(x) / x : 1;
    }
}

void LampLight::at(double y, int k, double &c, double &s) const {
    const double t = kTurn * kPulses[k] * (phase_ + (y - middle_) * down_);
    c = left_[k] * cos(t), s = left_[k] * sin(t);
}

void LampLight::row(int y, double part[X]) const {
    const double v = (std::min)((std::max)((y + 0.5) * Y / h_ - 0.5, 0.0), Y - 1.0);
    const int top = (std::min)((int)v, Y - 2);
    const double f = v - top;
    std::fill(part, part + X, 0.0);
    for (int k = 0; k < K; k++) {
        if (!left_[k]) continue;
        double c, s;
        at(y + 0.5, k, c, s);
        const double *re = shown_[k][0] + top * X, *im = shown_[k][1] + top * X;
        for (int i = 0; i < X; i++) part[i] += c * (re[i] + f * (re[i + X] - re[i])) + s * (im[i] + f * (im[i + X] - im[i]));
    }
    for (int i = 0; i < X; i++) part[i] = (std::min)((std::max)(part[i], -0.6), 0.6);
}

void LampLight::frame(const double light[S * X]) {
    enum { R = S / Y };
    double c[S][K], s[S][K], all = 0, turned = 0, weights[N];
    for (int j = 0; j < S; j++) for (int k = 0; k < K; k++) at((j + 0.5) * h_ / S, k, c[j][k], s[j][k]);
    const double power = (left_[0] * left_[0] + left_[1] * left_[1] + left_[2] * left_[2]) / 2;
    for (int a = 0; a < N; a++) {
        const int n = seen_[a]++;
        const double limit = n < 15 ? 1e9 : 0.03 + 4 * sqrt(spread_[a]);
        double dre[K] = {}, dim[K] = {}, norm = 0, in = 0, full = 0, off = 0, err = 0, lit = 0;
        int moved = 0;
        for (int j = a / X * R; j < (a / X + 1) * R; j++) {
            double &ref = ref_[j * X + a % X];
            const double l = light[j * X + a % X];
            int &age = age_[j * X + a % X];
            if (!n) ref = l, age = 0;
            double g = 0, ahead = 0;
            for (int k = 0; k < K; k++) {
                g += re_[k][a] * c[j][k] + im_[k][a] * s[j][k];
                ahead += kPulses[k] * (im_[k][a] * c[j][k] - re_[k][a] * s[j][k]);
            }
            const double floor1 = (std::max)(ref, 0.25), e = l / floor1 - 1, d = e - g, now = l / (std::max)(1 + g, 0.3);
            double w = ref > 0 ? ref * ref / (ref * ref + 4) : 0;
            if (!sure_ || fabs(d) > limit) {  // something moved, or the exposure changed: the scene is new, the lamps are the same
                ref = now, age = 0, moved++;
                continue;
            }
            ref += (std::max)(0.06, 1.0 / (++age + 1)) * (now - ref);
            w *= age / (age + 20.0);  // a new scene is not well known yet
            for (int k = 0; k < K; k++) dre[k] += w * d * c[j][k], dim[k] += w * d * s[j][k];
            norm += w, err += d * d, lit += w, in += w * e * g, full += w * g * g;
            off += w * d * ahead, all += w * ahead * ahead;
        }
        if (sure_) out_[a] += 0.05 * ((moved * 2 > R) - out_[a]);
        weights[a] = 0.02 * lit / R;
        if (moved * 2 > R || !sure_) {
            if (out_[a] > 0.8) seen_[a] = 0;  // nothing fits any more
            continue;
        }
        spread_[a] += (std::max)(0.03, 1.0 / (n + 2)) * (err / (R - moved) - spread_[a]);
        weights[a] = lit / R * (std::min)(1.0, (n + 1) / 15.0);
        turned += off;
        in_[a] += 0.06 * (in - in_[a]), full_[a] += 0.06 * (full - full_[a]);
        if (norm > 0) {
            const double step = (std::max)(kStep, 1.0 / (n + 6)) / norm;
            for (int k = 0; k < K; k++) {  // each pulse by its own strength, but a faint one gets only little of what may be another's
                const double by = step / (left_[k] * left_[k] / 2 + kFaint * power + 0.003);
                re_[k][a] += by * dre[k], im_[k][a] += by * dim[k];
            }
        }
    }
    // Neighbours see much the same lamps: a little towards them each frame. It also tells apart pulses that look alike within one area.
    auto around = [&](const double *v, int a) {
        double sum = 0, w = 0;
        auto add = [&](int b) { sum += v[b] * weights[b], w += weights[b]; };
        if (a % X) add(a - 1);
        if (a % X < X - 1) add(a + 1);
        if (a >= X) add(a - X);
        if (a < N - X) add(a + X);
        const double own = weights[a] + 1e-9;
        return (own * v[a] + kShare * sum) / (own + kShare * w);
    };
    double next[N];
    for (int k = 0; k < K; k++)
        for (double *v : {re_[k], im_[k]}) {
            for (int a = 0; a < N; a++) next[a] = around(v, a);
            memcpy(v, next, sizeof next);
        }
    // Applied by how well the prediction has fitted: 1 where the light went as predicted, 0 where it had nothing to do with it.
    for (int a = 0; a < N; a++) {
        double in = 0, full = 1e-12;
        for (int y = (std::max)(a / X - 1, 0); y <= (std::min)(a / X + 1, Y - 1); y++)
            for (int x = (std::max)(a % X - 1, 0); x <= (std::min)(a % X + 1, X - 1); x++) in += in_[y * X + x], full += full_[y * X + x];
        trust_[a] = (std::min)((std::max)(in / full, 0.0), 1.0);
        for (int k = 0; k < K; k++) shown_[k][0][a] = trust_[a] * re_[k][a], shown_[k][1][a] = trust_[a] * im_[k][a];
    }
    if (sure_ && all > 1e-6) {  // follow the mains, which is within 0.2 % of its frequency
        const double off = (std::min)((std::max)(turned / all, -1.0), 1.0) / kTurn;
        phase_ += 0.1 * off;
        rate_ = (std::min)((std::max)(rate_ + 0.0015 * off, turn_ * 0.998), turn_ * 1.002);
    }
}

double LampLight::amplitude() const {
    double sum = 0;
    for (int a = 0; a < N; a++) sum += hypot(shown_[1][0][a], shown_[1][1][a]) / N;
    return sum;
}

static inline __m128i mul32(__m128i a, __m128i b) {  // low 32 bits, any sign
    return _mm_unpacklo_epi32(_mm_shuffle_epi32(_mm_mul_epu32(a, b), 8), _mm_shuffle_epi32(_mm_mul_epu32(_mm_srli_epi64(a, 32), _mm_srli_epi64(b, 32)), 8));
}

static const struct Fine { uint16_t of[16385]; Fine() { for (int i = 0; i <= 16384; i++) of[i] = (uint16_t)lround(Camera::encodedAt(i / 64.0) * 256); } } fine;  // Camera::encoded in 1/256 codes

// The noise filter averages codes, and the sensor's curve is bent: the mean of noisy codes is darker than the code of the mean light, by up to
// 2 linear codes, and most in the colour with the most noise. In dim light that is lifted eightfold: blue was 9 codes short, so greys
// came out yellow-green (1 January 2027). How much follows from the noise and the curve.
void Processor::findLifted(bool averaged) {
    static const auto weight = [] { std::array<double, 13> w; double all = 0; for (int i = 0; i < 13; i++) all += w[i] = exp(-(i - 6) * (i - 6) / 8.0); for (double &x : w) x /= all; return w; }();
    for (int c = 0; c < 4; c++) {
        float want[9] = {}, *had = liftedFor_[c >> 1][c & 1];
        if (averaged) std::copy(noise_[c >> 1][c & 1], noise_[c >> 1][c & 1] + 8, want);
        want[8] = turn_ ? 0 : blackOff_[c == 1 ? 0 : c == 2 ? 2 : 1];
        if (!relift_ && fabsf(want[8] - had[8]) < 0.02f && std::equal(want, want + 8, had, [](float a, float b) { return fabsf(a - b) <= 0.05f * b; })) continue;
        std::copy(want, want + 9, had);
        double node[65];  // what to add, every 4 codes
        for (int i = 0; i <= 64; i++) {
            const int code = (std::min)(i * 4, 254);
            const double at = (std::min)((std::max)((code - 16) / 32.0, 0.0), 7.0), light = Camera::linear((uint8_t)code) / 64.0;
            const int b = (std::min)((int)at, 6), lo = (std::max)(code - 3, 0), hi = (std::min)(code + 3, 254);
            const double wide = kSigma * (want[b] + (want[b + 1] - want[b]) * (at - b)) * (Camera::linear((uint8_t)hi) - Camera::linear((uint8_t)lo)) / 64.0 / (hi - lo);
            auto of = [](double l) { return fine.of[(int)lround((std::min)((std::max)(l, 0.0), 256.0) * 64)]; };
            double mean = 0;
            for (int k = 0; k < 13; k++) mean += weight[k] * of(light + (k - 6) * 0.5 * wide);
            node[i] = i > 62 ? 0 : (std::max)(of(light) - mean, 0.0) + of(light - want[8]) - of(light);  // white stays it
        }
        uint16_t *to = lifted_[c >> 1][c & 1];
        for (int i = 0; i < kFineN; i++) {
            const int k = i >> 6, f = i & 63, v = (std::min)((std::max)(i * 16 + (int)(node[k] + (node[k + 1] - node[k]) * f / 64), 0), 255 * 256);
            to[i] = (uint16_t)((liftLut_[v >> 4] * (16 - (v & 15)) + liftLut_[(v >> 4) + 1] * (v & 15)) >> 4);
        }
        to[kFineN] = to[kFineN - 1];
    }
    relift_ = false;
}

// Black is right to some 0.3 codes only, more with more gain: the sensor holds it in steps of half a code with a part of its own that can't be read, and each
// colour's is another one. In dim light that is lifted up to eightfold, and dark parts came out magenta at one rate and green at the next (1 January
// 2027). There is no light below black, and the darkest parts of a picture have next to none: where they are about as near to it as it is unsure, that is
// black. Blue has the most gain and is the least sure: 2 codes at 8x. Of it, only what it has more than red and green counts, as light there is grey.
void Processor::addDims(const uint8_t *bayer, int from, int to) {
    const int size = w_ / 20;  // a cell: 32 x 32 pixels, 16 x 16 at 320 x 240
    for (int y = from; y < to; y++) {
        if (y & 2) continue;  // half the rows will do
        const uint8_t *in = bayer + (size_t)y * w_;
        Dim *d = &dims20_[y / size * 20];
        const int even = y & 1 ? 2 : 1, odd = y & 1 ? 1 : 0;
        for (int i = 0; i < 20; i++) {
            uint32_t a = 0, b = 0;
            for (int x = 0; x < size; x += 2) a += Camera::linear(*in++), b += Camera::linear(*in++);
            d[i].sum[even] += a, d[i].sum[odd] += b;
        }
    }
}

void Processor::findBlack() {
    const int size = w_ / 20, cells = h_ / size * 20;
    dimFrames_ = (std::min)(dimFrames_ + 1, (std::min)((std::max)(wantFps_, 8), 150));
    float light = 0;
    for (int c = 0; c < 3; c++) {
        float all[300];
        const float one = 1.0f / (size * size * (c == 1 ? 4 : 2) / 16 * 64);  // red and blue have a quarter of the pixels, half of them looked at
        for (int i = 0; i < cells; i++) {
            Dim &d = dims20_[i];
            all[i] = d.mean[c] += (d.sum[c] * one - d.mean[c]) / dimFrames_, d.sum[c] = 0;
        }
        std::nth_element(all, all + cells / 50, all + cells);
        float off = all[cells / 50] - blackIn / 64.0f;
        const float sure = blackUnsure[c];
        if (c == 2 && off > 0) off = (std::max)(off - (std::max)(light, 0.0f), 0.0f);  // less blue than the others is a warm light, not black
        blackOff_[c] = off < sure ? (std::max)(off, -4 * sure) : off * (std::max)((2.7f * sure - off) / (1.7f * sure), 0.0f);  // more than that is light
        if (c < 2) light += (off - blackOff_[c]) / 2;
    }
}

// lut: what the whole row gets, in 1/256 codes; part: what each area differs from that.
void Processor::evenRow(const uint8_t *in, const uint16_t *lut, uint8_t *out, int y, const double *part) {
    enum { X = LampLight::X };
    const int bw = w_ / X;
    int r[X];  // the change wanted at the areas' middles, Q20
    for (int i = 0; i < X; i++) {
        r[i] = (int)lround((std::min)(1 / (1 + part[i]) - 1, 0.9999) * (1 << 20));  // over 1, times steep_ is more than 32 bits hold
    }
    // Half a code matters here, so the rounding is spread over neighbours of the same colour.
    static const uint8_t kSpread[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    int add[8];
    for (int i = 0; i < 8; i++) add[i] = (kSpread[y >> 1 & 3][i >> 1] * 2 + 1) << 11;
    alignas(16) int now[640 + 8];
    for (int i = -1; i < X; i++) {  // from the middle of area i to the next one's
        const int x0 = (std::max)(i * bw + bw / 2, 0), x1 = (std::min)(x0 + (i < 0 ? bw / 2 : bw), w_);
        const int d = i < 0 || i == X - 1 ? 0 : (r[i + 1] - r[i]) / bw, a = r[(std::max)(i, 0)];
        __m128i v = _mm_setr_epi32(a, a + d, a + 2 * d, a + 3 * d);
        for (int x = x0; x < x1; x += 4, v = _mm_add_epi32(v, _mm_set1_epi32(4 * d))) _mm_storeu_si128((__m128i *)(now + x), v);  // up to 3 too far: the next one's
    }
    uint32_t both[256];
    for (int v = 0; v < 256; v++) both[v] = lut[v] | (uint32_t)steep_[v] << 16;
    for (int x = 0; x < w_; x += 8) {
        const __m128i v = _mm_loadl_epi64((const __m128i *)(in + x));
        auto four = [&](int k) {
            const __m128i b = _mm_setr_epi32(both[in[x + k]], both[in[x + k + 1]], both[in[x + k + 2]], both[in[x + k + 3]]);
            const __m128i more = _mm_srai_epi32(mul32(_mm_srai_epi32(_mm_load_si128((const __m128i *)(now + x + k)), 4), _mm_srai_epi32(b, 16)), 8);
            return _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(_mm_slli_epi32(_mm_and_si128(b, _mm_set1_epi32(0xFFFF)), 8), load8(add + k)), more), 16);
        };
        const __m128i o = _mm_packus_epi16(_mm_packs_epi32(four(0), four(4)), v);
        _mm_storel_epi64((__m128i *)(out + x), _mm_or_si128(o, _mm_cmpeq_epi8(v, _mm_set1_epi8(-1))));  // blown out: how far is not known
    }
}

// Corrects rows [from, to) of bayer into clean_ with this frame's predicted light, and sums their green pixels' light. In light,
// with the sensor's gamma undone: scaling the codes left bands in the dark parts, which the noise filter took for motion.
void Processor::deband(const uint8_t *bayer, int from, int to) {
    enum { X = LampLight::X, S = LampLight::S };
    const int w = w_, bw = w / X;
    static const struct Light { int of[256]; Light() { for (int v = 0; v < 256; v++) of[v] = (std::min)((int)Camera::linear((uint8_t)v), 16384); } } light;
    for (int y = from; y < to; y++) {
        const uint8_t *in = bayer + (size_t)y * w;
        uint8_t *out = clean_.data() + (size_t)y * w;
        uint16_t lut[256];
        double part[X], mean = 0;
        double *strip = strips_.data() + y * S / h_ * X;
        for (int i = 0; i < X; i++) {
            int32_t sum = 0;
            for (int x = i * bw + (y & 1), e = (i + 1) * bw; x < e; x += 2) sum += light.of[in[x]];  // GRBG: green at even x on even rows, odd x on odd rows
            strip[i] += sum - blackIn * (bw / 2);
        }
        lamps_[turn_ == Camera::kShort].row(y, part);
        for (double p : part) mean += p / X;
        double most = 0;
        for (double p : part) most = (std::max)(most, fabs(p));
        if (most < 0.0005) { memcpy(out, in, w); continue; }
        const int more = (int)lround(65536 / fmax(1 + mean, 0.34)) - 65536;  // 32 bits hold it, which is twice as fast
        int at[256];
        for (int v = 0; v < 256; v++) at[v] = light.of[v] + (((light.of[v] - blackIn) * more + 32768) >> 16);
        for (int v = 0; v < 256; v++) lut[v] = fine.of[(std::min)((std::max)(at[v], 0), 16384)];
        for (double &p : part) p = (1 + p) / (1 + mean) - 1;
        evenRow(in, lut, out, y, part);
    }
}

// Two exposures in turn (Settings::hdr): a long one, with less noise, and a short or darker one, which still has detail where the long one
// is blown out. Every frame gives a picture: what is in range in both is their mean, the one with less noise counting more; what is
// blown out in the long one comes from the short one, be it this frame or the last. Where the two differ by more than their noise
// something moved, and only this frame counts, unless it is blown out there. All of that by cells of 2 x 2 pixels, or colours would
// come apart. What is brighter than white then is bent back below it, and the result is raw codes again, dithered.
// Where a colour is blown out in the darker one too, rebuild() makes it up from the others.
// shortcut: under lamps whose bands stand still (60 fps with 60 Hz) short exposures keep them; a short one of a whole cycle would not
double Processor::leftOver(double times) {  // measured 28 December in daylight, camera 2, 1 to 16 rows: the same for the three colours
    static const double at[][2] = {{0.95, 0}, {1.03, 50}, {1.2, 235}, {1.45, 305}, {2, 305}, {2.7, 325}, {3.5, 355}};
    if (times <= at[0][0]) return 0;
    for (int i = 1; i < (int)_countof(at); i++) if (times < at[i][0]) return at[i - 1][1] + (at[i][1] - at[i - 1][1]) * (times - at[i - 1][0]) / (at[i][0] - at[i - 1][0]);
    return at[_countof(at) - 1][1];
}

void Processor::beginMerge(uint64_t id) {
    const size_t n = (size_t)w_ * h_;
    const int k = turn_ == Camera::kShort;
    Seen &now = seen_[k];
    Seen &other = seen_[!k];
    if (both_.size() != n) {
        both_.assign(n, 0);
        for (int x = 0, per = w_ / 160; x < w_ / 2; x++) {
            const int i = (std::max)(2 * x + 1 - per, 0) / (2 * per);
            between_[x] = {i, (std::max)((2 * x + 1 - per) / (2.0f * per) - i, 0.0f)};
        }
        for (Seen &v : seen_) v.light.assign(n, 0), v.is = 0, v.whole = false;
        for (int i = 0; i < kLevels; i++) quiet_[i] = 12 + i / 2.0f;
        memset(black_, 0, sizeof black_);
    }
    merged_ = darks_ = 0, memset(darker_, 0, sizeof darker_);
    for (int i = 0; i < kLevels; i++) per_[i] = 1 / (9.4f * quiet_[i]);  // alike up to 3 standard deviations, different from 6 on, which is 1.8 and 3.7 of a single cell
    light_ = (std::min)((std::max)(light_, 0.1f), 100.0f);
    // Light is counted in what the picture is to have. When that changes, the other frame's is still in the old measure: one picture
    // came out darker or brighter whenever the exposure moved (30 December: 5 codes for a step of 12 %, after another mode was picked).
    // This one's too, whose rows are overwritten as they arrive: if the rest gets lost, the lower ones stay.
    for (Seen *s : {&other, &now}) if (const float by = asked_ / s->asked; s->is > 0 && asked_ > 0 && s->asked > 0 && by != 1) {
        for (int16_t &v : s->light) v = (int16_t)(std::min)((std::max)(v * by, -(float)kMostLight), (float)kMostLight);
        s->fade = (int16_t)(std::min)(s->fade * by, 32000.0f), s->full = (int16_t)(std::min)(s->full * by, 32000.0f), s->asked = asked_;
    }
    now.asked = asked_;
    pairs_ = other.whole && other.is > 0 && (!id || !other.id || (id > other.id && id - other.id < 30));
    begun_ |= pairs_;
    now.rows = (std::max)(wantExposure_, 1);
    if (k && other.rows && (emptiedFor_[0] != now.rows || emptiedFor_[1] != other.rows || emptiedOwn_ != own_)) {
        emptiedFor_[0] = now.rows, emptiedFor_[1] = other.rows, emptiedOwn_ = own_;
        const double part = (double)now.rows / other.rows;  // of a whole frame's exposure
        for (int v = 0; v < 256; v++) {
            const double seen = (std::min)((int)Camera::linear((uint8_t)v), 16384) - blackIn;
            double lo = 0, hi = (std::max)(seen, 0.0);
            for (int i = 0; i < 16; i++) { const double m = (lo + hi) / 2; (m + leftOver(m / own_ / part / 16384) * own_ > seen ? hi : lo) = m; }
            emptied_[v] = (int16_t)lround(seen > 0 ? hi : seen);
        }
    }
    const bool empty = k && other.rows;
    for (int c = 0; c < 3; c++) {
        const float times = (std::min)((std::max)(times_[c], 0.1f), 10.0f) / 4 / light_;
        for (int v = 0; v < 256; v++) here_[c][v] = (int16_t)(std::min)(lround((empty ? emptied_[v] : (std::min)((int)Camera::linear((uint8_t)v), 16384) - blackIn) * times), (long)kMostLight);
    }
    if (k && now.is > 0) for (auto &row : black_) for (float &b : row) b *= now.is / light_;
    now.id = id, now.is = light_, now.fade = here_[0][early_ ? 130 : 170], now.full = here_[0][early_ ? 165 : 215];  // or it changes from one to the other pixel by pixel
    // Of the noise in the dark, one part comes before the gain and one, at 1x 0.83 times as much of its square, after it (measured 28 December).
    now.counts = (float)(std::max)(wantExposure_, 1) * (std::max)(wantExposure_, 1) / (1 + 0.83f / (own_ * own_));
    if (k && !(fabsf(logf(own_ / blackOwn_)) < 0.3f)) blackOwn_ = own_, blackKnown_ = 0;
    if (k && !blackKnown_) memset(black_, 0, sizeof black_), now.counts *= 1e-3f, memset(per_, 0, sizeof per_);  // until its black is known it shows only what is blown out in the long one, and nothing passes for something that moved
    if (k) memset(tints_, 0, sizeof tints_), tinted_ = 0;
    // Straight up to a quarter of white, then a logarithm to the brightest there is, slowly followed. So with nothing over white the
    // picture is as with one exposure, and going over to that (AutoControl) shows no step.
    if (k) memset(above_, 0, sizeof above_), cellsSeen_ = 0;
    logs_.assign((size_t)80 * (h_ * 80 / w_), 0.0f), squares_ = logs_;
    if (baseBy_.size() != logs_.size()) baseBy_ = baseAt_ = logs_, based_ = false;
    if (tone_.empty()) toneTop_ = brightest_ = keptTop_, keptTop_ = 1;
    if (tone_.empty() || fabsf(brightest_ / toneTop_ - 1) > 0.04f || (brightest_ == 1 && toneTop_ > 1) || fabsf(room_ - roomed_) > 0.01f) {
        roomed_ = room_;
        toneTop_ *= (std::min)((std::max)(brightest_ / toneTop_, 0.97f), 1.03f);
        evenTop_ = toneTop_ < 1.1f ? toneTop_ : 1.1f * powf(toneTop_ / 1.1f, -0.25f);  // the brighter it is, the more it would fill the picture with white
        squeeze_ = logf(evenTop_ * kWhite / kEvenFrom) / logf((std::max)(toneTop_, 1.0f) * kWhite / kEvenFrom);
        const float top = 1 + ((std::min)((std::max)(toneTop_, 1.0f), 1.1f) - 1) * 10 * room_;
        const double knee = 0.25, over = top - knee;
        double lo = 1e-6, hi = 1e6;  // of the curve's bend, so that it goes on from the straight part without a kink
        for (int i = 0; i < 60; i++) { const double c = sqrt(lo * hi); ((1 - knee) * c > log(1 + over * c) ? hi : lo) = c; }
        const bool bends = over > 1 - knee + 1e-3;
        tone_.resize(8 * kWhite + kLightBlack + 1);
        for (int i = 0; i < (int)tone_.size(); i++) {
            const double x = (i - kLightBlack) / (double)kWhite, y = !bends || x <= knee ? x : knee + (1 - knee) * log(1 + (x - knee) * hi) / log(1 + over * hi);
            tone_[i] = fine.of[(int)lround((std::min)((std::max)(blackIn + y * (16384 - blackIn), 0.0), 16384.0))];
        }
    }
}

// The colours that are blown out in a cell of 2 x 2 pixels, from those that are not: as bright against them as in the parts of the picture
// that are nearly as bright. In warm light red and green are blown out long before blue is. With all of them blown out it is as bright as
// what blows out the last of them. A colour is never made darker than it was seen, so a red lamp stays red.
// At 1x the pixels themselves run full, and 6 % of what is too much for green and red goes to the others (measured 28 December).
// At 640 x 480 and 120 fps (early_) a pixel comes out full from code 163 on, half of them by code 190, each from a point of its own
// (30 December). So full says little there, and such a colour can also be made darker than it was seen.
void Processor::rebuild(const uint8_t *upper, const uint8_t *lower, int16_t *up, int16_t *low) {
    const float seen[3] = {(up[0] + low[1]) / 2.0f, (float)up[1], (float)low[0]}, spill = own_ < 1.5f && !early_ ? 0.062f : 0;
    const int codes[3] = {(std::max)(upper[0], lower[1]), upper[1], lower[0]};
    auto blown = [](int code) { return (std::min)((std::max)((code - 240) / 15.0f, 0.0f), 1.0f); };
    float part[3], most[3];
    int last = 0;
    for (int c = 0; c < 3; c++) {
        part[c] = blown(codes[c]), most[c] = here_[c][early_ ? 190 : 255];
        if (most[c] / tint_[c] > most[last] / tint_[last]) last = c;
    }
    float light = 0, sure = 0;
    for (int c = 0; c < 3; c++) {
        float over = 0, by = 0;
        if (spill) for (int o = 0; o < 3; o++) if (o != c) over += part[o], by += part[o] * tint_[o] / most[o];
        const float w = 1 - part[c] + (c == last ? 0.01f : 0);
        light += w * ((early_ ? (std::min)(seen[c], most[c]) : seen[c]) + spill * most[c] * over) / (tint_[c] + spill * most[c] * by), sure += w;
    }
    light /= sure;
    auto raise = [&](int16_t &v, uint8_t code, int c) {
        if (early_) {
            const float least = here_[c][163], is = light * tint_[c] < least / 2 ? most[c] : (std::max)(light * tint_[c], least);  // under half: a coloured light
            v = (int16_t)(std::min)(v + blown(code) * (is - v), (float)kMostLight);
            return;
        }
        if (const float more = light * tint_[c] - v; more > 0) v = (int16_t)(std::min)(v + blown(code) * more, (float)kMostLight);
    };
    raise(up[0], upper[0], 0), raise(up[1], upper[1], 1), raise(low[0], lower[0], 2), raise(low[1], lower[1], 0);
}

void Processor::findBase() {
    const int n = (int)logs_.size(), rows = n / 80, r = 3;
    const float each = 4.0f / (w_ / 80) / (w_ / 80);
    std::vector<float> t(n);
    auto box = [&](std::vector<float> &v) {  // the mean of 7 x 7 blocks
        for (int y = 0; y < rows; y++) for (int x = 0; x < 80; x++) {
            float s = 0;
            const int a = (std::max)(x - r, 0), b = (std::min)(x + r, 79);
            for (int i = a; i <= b; i++) s += v[y * 80 + i];
            t[y * 80 + x] = s / (b - a + 1);
        }
        for (int y = 0; y < rows; y++) {
            const int a = (std::max)(y - r, 0), b = (std::min)(y + r, rows - 1);
            for (int x = 0; x < 80; x++) { float s = 0; for (int i = a; i <= b; i++) s += t[i * 80 + x]; v[y * 80 + x] = s / (b - a + 1); }
        }
    };
    for (int i = 0; i < n; i++) logs_[i] *= each, squares_[i] *= each;
    box(logs_), box(squares_);
    for (int i = 0; i < n; i++) {
        const float v = (std::max)(squares_[i] - logs_[i] * logs_[i], 0.0f), a = v / (v + 0.15f);  // 0.15: changes of less than 0.4 stops are detail
        squares_[i] = a, logs_[i] *= 1 - a;
    }
    box(logs_), box(squares_);
    const float part = based_ ? 0.25f : 1;
    for (int i = 0; i < n; i++) baseBy_[i] += (squares_[i] - baseBy_[i]) * part, baseAt_[i] += (logs_[i] - baseAt_[i]) * part;
    based_ = true;
}

void Processor::setShading(const uint16_t *map) {
    std::lock_guard<std::mutex> lk(lock_);
    if (!map) { haveMap_ = false; return; }
    if (haveMap_ && !memcmp(map, map_, sizeof map_)) return;  // unchanged: keep the built gains
    memcpy(map_, map, sizeof map_);
    haveMap_ = mapChanged_ = true;
}

// The grid, interpolated between cell centres, to a gain per pixel. Once per calibration,
// strength or size change; not per frame.
void Processor::buildGain() {
    uint16_t m[kShadeN];
    {
        std::lock_guard<std::mutex> lk(lock_);
        memcpy(m, map_, sizeof m);
        mapChanged_ = false;
    }
    const int w = w_, h = h_;
    const double k = t_.shadingStrength / 100.0;
    gain_.resize((size_t)w * h);
    // Cell pair and weight of the second; past the outer cell centres the slope continues
    // (weights below 0 or above 1), as vignetting is steepest in the corners.
    auto at = [](double f, int n, int &i0, int &i1) {
        i0 = (int)floor(f);
        i0 = i0 < 0 ? 0 : i0 > n - 2 ? n - 2 : i0, i1 = i0 + 1;
        return f - i0;
    };
    // A cell's samples of one Bayer phase centre half a pixel off the cell's centre: x - (x&1) + 1.
    for (int y = 0; y < h; y++) {
        int y0, y1;
        double ay = at((y - (y & 1) + 1.0) * kShadeH / h - 0.5, kShadeH, y0, y1);
        for (int x = 0; x < w; x++) {
            int x0, x1;
            double ax = at((x - (x & 1) + 1.0) * kShadeW / w - 0.5, kShadeW, x0, x1);
            const uint16_t *g = m + ((y & 1) * 2 + (x & 1)) * kShadeW * kShadeH;
            double v = (g[y0 * kShadeW + x0] * (1 - ax) + g[y0 * kShadeW + x1] * ax) * (1 - ay) +
                       (g[y1 * kShadeW + x0] * (1 - ax) + g[y1 * kShadeW + x1] * ax) * ay;
            v = 4096 + (v - 4096) * k;
            gain_[(size_t)y * w + x] = (uint16_t)lround(v < 1024 ? 1024 : v > 32768 ? 32768 : v);
        }
    }
    gainStrength_ = t_.shadingStrength;
}

// Without the noise filter: from whole codes to 1/256 codes. The camera's own rounding is spread over the code (its noise is larger,
// so that costs nothing), or a steep curve would leave gaps between its codes.
void Processor::widen(const uint8_t *bayer, int from, int to) {
    for (int y = from; y < to; y++) {
        const uint8_t *__restrict in = bayer + (size_t)y * w_;
        uint16_t *__restrict out = filtered_.data() + (size_t)y * w_;
        uint8_t d[64 + 8];  // another one each frame, or the output's dither would add up with it
        const int turn = frame_ * 39 & 63;
        memcpy(d, kBlueNoise[(y + frame_ * 27) & 63], 64), memcpy(d + 64, d, 8);
        const __m128i zero = _mm_setzero_si128();
        for (int x = 0; x < w_; x += 8) {
            const __m128i v = _mm_loadl_epi64((const __m128i *)(in + x)), at = _mm_unpacklo_epi8(zero, v), full = _mm_cmpeq_epi16(_mm_unpacklo_epi8(v, v), _mm_set1_epi16(-1));  // white stays it
            const __m128i o = _mm_subs_epu16(_mm_add_epi16(at, _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(d + ((x + turn) & 63))), zero)), _mm_set1_epi16(128));
            _mm_storeu_si128((__m128i *)(out + x), _mm_or_si128(_mm_and_si128(full, at), _mm_andnot_si128(full, o)));
        }
        liftRow(out, out, w_, y);
    }
}

// Only the part above black is scaled, so corners don't turn grey in the dark.
void Processor::shade(int from, int to) {
    const size_t a = (size_t)from * w_, b = (size_t)to * w_;
    const uint16_t *__restrict g = gain_.data();
    uint16_t *__restrict out = filtered_.data();
    for (size_t i = a; i < b; i++) {
        const uint32_t v = out[i], d = v > kBlack * 256 ? v - kBlack * 256 : 0;  // branch-free, so it vectorises
        const uint32_t o = v - d + ((d * g[i] + 2048) >> 12);
        out[i] = (uint16_t)(o < 65280 ? o : 65280);
    }
}

void ShadingCalibrator::add(const uint8_t *bayer, int w, int h) {
    uint8_t lut[4096];
    Processor::liftCurve(1, lut);
    for (int y = 0; y < h; y++) {
        const uint8_t *row = bayer + (size_t)y * w;
        const int base = (y & 1) * 2 * kShadeW * kShadeH + y * kShadeH / h * kShadeW;
        for (int x = 0; x < w; x++) {
            int i = base + (x & 1) * kShadeW * kShadeH + x * kShadeW / w, v = lut[row[x] << 4];
            sum_[i] += v > kBlack ? v - kBlack : 0;
            n_[i]++;
            clipped_ += row[x] >= 250;
        }
    }
    total_ += (uint64_t)w * h;
    frames_++;
}

int ShadingCalibrator::finish(uint16_t map[kShadeN]) const {
    if (clipped_ * 200 > total_) return kCalTooBright;  // over 0.5 % clipped
    const int cells = kShadeW * kShadeH;
    for (int p = 0; p < 4; p++) {
        const uint64_t *s = sum_ + p * cells;
        const uint32_t *n = n_ + p * cells;
        double ref = 0;  // the four centre cells
        for (int cy = kShadeH / 2 - 1; cy <= kShadeH / 2; cy++)
            for (int cx = kShadeW / 2 - 1; cx <= kShadeW / 2; cx++) ref += (double)s[cy * kShadeW + cx] / n[cy * kShadeW + cx] / 4;
        if (ref < 20) return kCalTooDark;
        for (int i = 0; i < cells; i++) {
            double mean = n[i] ? (double)s[i] / n[i] : 0, g = mean > 0 ? ref / mean : 4;
            g = g < 0.5 ? 0.5 : g > 4 ? 4 : g;
            map[p * cells + i] = (uint16_t)lround(g * 4096);
        }
    }
    return kCalDone;
}

// Running average per Bayer pixel, with three defences against ghosting, as in TAA:
//  - the history is clamped to the current frame's 3x3 same-colour neighbourhood: its mean plus or minus
//    1.25 standard deviations (variance clipping) and half a noise level, so what moved away can't linger;
//  - where the picture moves, the new sample is a spatial estimate (the mean of the neighbours within
//    3 noise levels of the pixel: edges stay sharp), so moving parts are not left noisy;
//  - the motion test takes the larger of two measures of the difference to the history: the mean absolute
//    difference of the pixel and its two same-colour neighbours in the row (textured motion), and the
//    signed mean over 5 x 5 pixels (faint motion: noise cancels out, a real change doesn't).
// How much a new frame counts depends on how sure the average is (a Kalman filter's gain): see age_.
// What counts as noise follows the camera: from the quietest quarter of the last frame's differences,
// so a face or hands moving over much of the picture don't count as noise.
// Row y needs rows y-2..y+2 of the frame (rows() keeps two rows behind).
// SSE2, as one pixel at a time took 9 ms of the 13 a frame has at 75 fps. Divisions go through floats, cut to whole
// numbers: exact here, as every dividend is at most 2^24 and every divisor small. w is a multiple of 4.
static inline __m128i divi(__m128i a, __m128i b) { return _mm_cvttps_epi32(_mm_div_ps(_mm_cvtepi32_ps(a), _mm_cvtepi32_ps(b))); }
static inline __m128i abs32(__m128i a) { const __m128i s = _mm_srai_epi32(a, 31); return _mm_sub_epi32(_mm_xor_si128(a, s), s); }

// How much each test for motion counts, found with eyetest ghost and a recording of a dark room: the 5 x 5 mean of this frame, the
// same over the last frames (kSlowPart new per frame), and the pixel alone. kOff, in noise levels, makes the means decide sharply.
static const float kPool = 1.1f, kSlow = 3.3f, kAlone = 0.83f, kSlowPart = 0.35f, kOff = 1.9f;
// A row of 16-bit numbers a colour, w and a little more.
struct Row { alignas(32) uint16_t r[640 + 16], g[640 + 16], b[640 + 16]; };

static inline bool bright(const uint8_t *a, const uint8_t *b) {  // one of the next 32 in two rows over 240
    const __m128i m = _mm_max_epu8(_mm_max_epu8(load8(a), load8(a + 16)), _mm_max_epu8(load8(b), load8(b + 16)));
    return _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_subs_epu8(m, _mm_set1_epi8((char)240)), _mm_setzero_si128())) != 0xFFFF;
}

typedef uint16_t Lut[3][Processor::kFineN];

#define ROWS(name) name##Sse2
#include "rows.inl"
#undef ROWS
#define ROWS(name) name##Avx2
#define WIDE
#include "rows.inl"
#undef ROWS
bool Processor::wide = canWide();
void Processor::denoise(const uint8_t *bayer, int from, int to) {
    if (wide) denoiseAvx2(bayer, from, to); else denoiseSse2(bayer, from, to);
    if (to == h_) measureNoise();  // for the next frame
}

// The noise's usual course with brightness, dark to bright: measured at gain 16 and 63 in a lit scene.
static const float kNoiseCourse[8] = {1, 1.15f, 1.1f, 0.8f, 0.62f, 0.55f, 0.55f, 0.5f};

// Per colour and brightness: the quietest quarter of the frame's differences (times 1.5: pure noise's median, measured on the
// ghost bench). A brightness that is mostly one moving thing would call motion noise, so each keeps near the usual course
// through the colour's middle level.
static const float kSharedNone = 17;  // what comes out when none is shared (1.5 to 2.2 times that from the cameras, compressed)
void Processor::measureNoise() {
    double frames = 0, pixels = 0;
    for (int c = 0; c < 4; c++) {
        float q[8], order[8];
        uint32_t count[8], all = 0, sum = 0;
        for (int b = 0; b < 8; b++) {
            const uint32_t *h = hist_[c >> 1][c & 1][b];
            uint32_t n = 0, at = 0;
            for (int i = 0; i < 256; i++) n += h[i];
            frames += (double)n * most_[c >> 1][c & 1][b], pixels += n;
            count[b] = n = n <= (uint32_t)(w_ * h_) / 1200 ? 0 : n;  // too few to tell
            all += n;
            int i = 0;
            while (i < 255 && at + h[i] < n / 4) at += h[i++];
            q[b] = n ? i + (n / 4 - at) / (float)(h[i] ? h[i] : 1) : 0;
            order[b] = q[b] / kNoiseCourse[b];
        }
        float mid = 0;
        for (int k = 0; k < 8 && sum * 2 <= all; k++) {  // the middle level, weighted by pixels
            int least = -1;
            for (int b = 0; b < 8; b++) if (count[b] && (least < 0 || order[b] < order[least])) least = b;
            if (least < 0) break;
            mid = order[least], sum += count[least], count[least] = 0;
        }
        for (int b = 0; b < 8; b++) {
            const float usual = mid * kNoiseCourse[b], v = 1.5f * (q[b] == 0 ? usual : q[b] < usual / 2 ? usual / 2 : q[b] > usual * 1.8f ? usual * 1.8f : q[b]);
            float &n = noise_[c >> 1][c & 1][b];
            n = (n + (v < 1 ? 1 : v > 60 ? 60 : v)) / 2;  // half the last frame's: a few dots' estimate jumps about
        }
    }
    stacked_ = pixels ? frames / pixels : 0;
    for (int c = 0; squeezed_ && c < 4; c++) {  // the quietest quarter again, of pixels that stand still
        const uint32_t *h = sharing_[c >> 1][c & 1];
        uint32_t n = 0, at = 0;
        for (int i = 0; i < 256; i++) n += h[i];
        if (n < 100) continue;
        int i = 0;
        while (at + h[i] < n / 4) at += h[i++];
        const float q = i + (n / 4 - at) / (float)(std::max)(h[i], 1u);
        sharedOf_[c >> 1][c & 1] += ((std::min)((std::max)(q / kSharedNone, 1.0f), 4.0f) - sharedOf_[c >> 1][c & 1]) / 8;
    }
    memset(sharing_, 0, sizeof sharing_);
}



// u, c, d: the rows above, at and below (padded: index -1 and w are valid), in 1/256 codes; out in 1/16 codes.
static void demosaicRow(const uint16_t *__restrict u, const uint16_t *__restrict c, const uint16_t *__restrict d, bool evenRow, int w, Row &o) {
    auto put = [&](int x, int r, int g, int b) { o.r[x] = (uint16_t)((r + 8) >> 4), o.g[x] = (uint16_t)((g + 8) >> 4), o.b[x] = (uint16_t)((b + 8) >> 4); };
    if (evenRow) {  // GRBG: even rows G R G R
        for (int x = 0; x < w; x += 2) {
            int l = c[x - 1], g0 = c[x], r1 = c[x + 1], g2 = c[x + 2];
            put(x, (l + r1 + 1) >> 1, g0, (u[x] + d[x] + 1) >> 1);  // G between R
            put(x + 1, r1, (u[x + 1] + d[x + 1] + g0 + g2 + 2) >> 2, (u[x] + u[x + 2] + d[x] + d[x + 2] + 2) >> 2);  // R
        }
    } else {        // odd rows B G B G
        for (int x = 0; x < w; x += 2) {
            int gl = c[x - 1], b0 = c[x], g1 = c[x + 1], b2 = c[x + 2];
            put(x, (u[x - 1] + u[x + 1] + d[x - 1] + d[x + 1] + 2) >> 2, (u[x] + d[x] + gl + g1 + 2) >> 2, b0);  // B
            put(x + 1, (u[x + 1] + d[x + 1] + 1) >> 1, g1, (b0 + b2 + 1) >> 1);  // G between B
        }
    }
}

// At 320 x 240 the sensor makes each pixel of four of its own, alike in colour and two apart: columns 4i and 4i + 2 for the even
// pixels, but 4i + 3 and 4i + 5 for the odd ones; rows 4j and 4j + 2, and 4j + 1 and 4j + 3. So the colours lie 3, 1, 3, 1 of its columns
// apart and 1, 3, 1, 3 rows, not evenly, and edges would get coloured rims. Each pixel is worked out an eighth of the way to the next one
// of its colour, by a cubic through four of them: then they lie evenly. (Measured 28 December by the dark pattern of both sizes, in every
// mode of both cameras; against a still scene at 640 x 480 a quarter less error at edges. The groups can't be moved.)
void Processor::place(int ready) {
    const int w = w_, h = h_;
    const __m128i sign = _mm_set1_epi16((short)0x8000), k0 = _mm_set1_epi32((int)((uint32_t)-37 << 16 | (-49 & 0xFFFF))), k1 = _mm_set1_epi32((int)((uint32_t)-7 << 16 | 93));
    auto toward = [&](__m128i away, __m128i own, __m128i next, __m128i after) {  // -49, 987, 93, -7 of 1024
        away = _mm_xor_si128(away, sign), own = _mm_xor_si128(own, sign), next = _mm_xor_si128(next, sign), after = _mm_xor_si128(after, sign);
        const __m128i lo = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(away, own), k0), _mm_madd_epi16(_mm_unpacklo_epi16(next, after), k1));
        const __m128i hi = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(away, own), k0), _mm_madd_epi16(_mm_unpackhi_epi16(next, after), k1)), half = _mm_set1_epi32(512);
        const __m128i to = _mm_adds_epi16(own, _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(lo, half), 10), _mm_srai_epi32(_mm_add_epi32(hi, half), 10)));
        return _mm_xor_si128(_mm_min_epi16(to, _mm_set1_epi16(65280 - 32768)), sign);  // beside an edge it goes over white, which the curves have no place for: white turned black
    };
    uint16_t *across = placed_.data() + (size_t)w * h;
    for (; acrossed_ < ready; acrossed_++) {
        uint16_t row[640 + 16], *q = row + 4;
        memcpy(q, filtered_.data() + (size_t)acrossed_ * w, w * 2);
        for (int k = 1; k <= 4; k++) q[-k] = q[k], q[w - 1 + k] = q[w - 1 - k];
        const __m128i even = _mm_set1_epi32(0xFFFF);
        for (int x = 0; x < w; x += 8) {
            const __m128i l = load8(q + x - 2), r = load8(q + x + 2), l4 = load8(q + x - 4), r4 = load8(q + x + 4);
            _mm_storeu_si128((__m128i *)(across + (size_t)acrossed_ * w + x), toward(pick(even, l, r), load8(q + x), pick(even, r, l), pick(even, r4, l4)));
        }
    }
    for (; placedRows_ < (ready == h ? h : ready - 4); placedRows_++) {
        const int y = placedRows_, d = y & 1 ? 2 : -2;
        auto at = [&](int r) { return across + (size_t)(r < 0 ? -r : r >= h ? 2 * (h - 1) - r : r) * w; };
        const uint16_t *a = at(y - d), *o = at(y), *b = at(y + d), *c = at(y + 2 * d);
        for (int x = 0; x < w; x += 8) _mm_storeu_si128((__m128i *)(placed_.data() + (size_t)y * w + x), toward(load8(a + x), load8(o + x), load8(b + x), load8(c + x)));
    }
}

// Demosaics one GRBG row after the brightness/contrast/gamma table and the saturation/hue matrix; out: w numbers of blue, of green
// and of red. Rows and columns past the edge mirror, which keeps the pattern.
void Processor::line(int y, uint16_t *out) {
    const Tables &t = t_;
    const int w = w_, h = h_;
    Row row;
    if (t.sharp) {
        for (; greened_ < (std::min)(h, y + 3); greened_++) wide ? toGreenAvx2(greened_) : toGreenSse2(greened_);
        if (!y) std::fill(slope_[1].begin(), slope_[1].end(), (short)0);
        wide ? slopesAvx2(y) : slopesSse2(y);
        const short *g[3], *d[3];
        for (int i = 0; i < 3; i++) {
            const int r = y + i - 1;
            const size_t at = (size_t)((r < 0 ? 1 : r >= h ? h - 2 : r) & 7) * (w / 2 + 16) + 1;
            g[i] = &own_g_[at], d[i] = &own_d_[at];
        }
        (wide ? coloursAvx2 : coloursSse2)(mosaic() + (size_t)y * w, g, d, slope_[y & 1].data(), slope_[~y & 1].data(), y & 1, w, row);
    } else {
        const uint16_t *rows[3];
        for (int i = 0; i < 3; i++) {
            int sy = y + i - 1;
            sy = sy < 0 ? -sy : sy >= h ? 2 * (h - 1) - sy : sy;  // mirror: keeps the Bayer pattern
            const uint16_t *s = mosaic() + (size_t)sy * w;
            uint16_t *r = &pad_[(size_t)i * (w + 2)];
            memcpy(r + 1, s, w * sizeof *r);
            r[0] = s[1], r[w + 1] = s[w - 2];
            rows[i] = r + 1;
        }
        demosaicRow(rows[0], rows[1], rows[2], (y & 1) == 0, w, row);
    }
    if (y % 4 == 1) {
        for (int x = 2; x < w; x += 4) {
            const int r = row.r[x] >> 4, g = row.g[x] >> 4, b = row.b[x] >> 4;
            giving_[0][r]++, giving_[1][g]++, giving_[2][b]++;
            dims_[(r * 77 + g * 150 + b * 29) >> 8]++, lows_[(std::min)(r, (std::min)(g, b))]++, highs_[(std::max)(r, (std::max)(g, b))]++;
        }
        looked_ += w / 4;
    }
    (wide ? t.colour == 0 ? finishAvx2<0> : t.colour == 1 ? finishAvx2<1> : finishAvx2<2> : t.colour == 0 ? finishSse2<0> : t.colour == 1 ? finishSse2<1> : finishSse2<2>)(row, w, t.plain ? nullptr : t.autoLevels ? &levelled_ : &t.lut, t.rgb, out);
    if (t.mirror) for (int c = 0; c < 3; c++) std::reverse(out + c * w, out + (c + 1) * w);
}

void Processor::begin(Format f, uint8_t *out, bool bottomUp, uint64_t id) {
    bool fresh;
    {
        std::lock_guard<std::mutex> lk(lock_);
        t_ = wanted_;
        fresh = fresh_ || starts_;  // the frame to start from was dropped halfway
        fresh_ = false;
        early_ = w_ == 640 && wantFps_ > 100, mendedRows_ = 0;
        if (wantPeriod_ != lightPeriod_ || wantLines_ != frameLines_) {  // new mode or setting: start over
            lightPeriod_ = wantPeriod_, frameLines_ = wantLines_;
            lastId_[0] = lastId_[1] = 0, exposure_[0] = exposure_[1] = 0;
        }
    }
    banding_ = lightPeriod_ > 0 && w_ > 0;
    debanded_ = 0;
    id_ = id;
    if (banding_) {
        const double perRow = 1 / (2 * lightPeriod_);
        const int k = turn_ == Camera::kShort;
        int &exposure = exposure_[k];
        const uint64_t last = lastId_[k];
        if (clean_.size() != (size_t)w_ * h_) clean_.assign((size_t)w_ * h_, 0);
        if (!exposure) lamps_[k].start(frameLines_ * perRow, perRow, h_), exposure = (std::max)(wantExposure_, 1);
        strips_.assign(LampLight::S * LampLight::X, 0.0);
        const bool same = wantExposure_ <= 0 || wantExposure_ == exposure;
        if (!same) exposure = wantExposure_;
        const int every = turn_ ? 2 : 1;
        lamps_[k].next(exposure, same, id && last && id > last && id - last < 1000 ? (int)(id - last) : every, t_.tube, every);
    }
    bool changed;
    {
        std::lock_guard<std::mutex> lk(lock_);
        t_.shading = t_.shading && haveMap_;  // on, but never calibrated: nothing to do
        changed = mapChanged_;
    }
    if (turn_) beginMerge(id);
    else toneTop_ = brightest_ = 1, tone_.clear(), based_ = false, begun_ = true;
    if (!t_.autoLevels) blackAt_ = t_.black, whiteAt_ = t_.white;
    else level(t_.lut, t_.tone, blackAt_, whiteAt_, levelled_);
    f_ = f, out_ = out, bottomUp_ = bottomUp;
    for (Step &s : steps_) s.seen = s.done = 0;
    dimRows_ = calmed_ = split_ = steadied_ = denoised_ = widened_ = shaded_ = nextPair_ = coloured_ = cells_ = greened_ = padded_ = lined_ = acrossed_ = placedRows_ = 0;
    if (t_.shading && (changed || gainStrength_ != t_.shadingStrength || gain_.size() != (size_t)w_ * h_)) buildGain();
    if (filtered_.size() != (size_t)w_ * h_ + 16) filtered_.assign((size_t)w_ * h_ + 16, 0);  // 16: rows are read in whole vectors, past the end of the last one
    if (w_ == 320) placed_.resize((size_t)w_ * h_ * 2);
    frame_++;
    grain_ = 2;
    starts_ = false;
    if (!t_.denoise) { findLifted(false); return; }
    if (state_.size() != (size_t)w_ * h_) {
        steady_.assign((size_t)w_ * h_, 0);
        state_.assign((size_t)w_ * h_, 0), age_.assign((size_t)w_ * h_, 8), drift_.assign((size_t)w_ * h_, 0), off_.assign((size_t)(w_ + 8) * 8, 0);
        fresh = true;
    }
    if (fresh) {
        starts_ = true;  // step() starts the running average from the first frame
        for (auto &row : noise_) for (auto &col : row) std::fill(col, col + 8, 4.0f);
    }
    // How many frames to average, for each brightness: in automatic as many as it takes until the noise left in the finished
    // picture is `calm` codes. An average of n frames leaves 1/sqrt(2n - 1) of the noise, which is what was found in the last
    // frame times what the lift and the levels make of it: so the dark parts, and every part in little light, get more frames than bright ones.
    const double calm = 0.25;  // less than 8 bits can show (0.29)
    double grain = 0;
    for (int b = 0; b < 8; b++) {
        const double steep = (liftLut_[(b * 32 + 24) * 16] - liftLut_[(b * 32 + 8) * 16]) / 4096.0 * 255 / (whiteAt_ - blackAt_);
        for (int c = 0; c < 4; c++) {
            const double left = kSigma * noise_[c >> 1][c & 1][b] * steep / calm;
            most_[c >> 1][c & 1][b] = t_.adapts ? (float)(std::min)((std::max)((left * left + 1) / 2, 2.0), (double)kMostFrames) : (float)(2 * pow(kMostFrames / 2.0, t_.strength / 100.0));
            grain += left * calm / sqrt(2 * (std::min)((double)most_[c >> 1][c & 1][b], (std::max)(stacked_, 1.0)) - 1) / 32;
        }
    }
    if (stacked_ > 0) grain_ = grain;
    // Below `lo` keep most of the average, from `hi` up take the new value (motion).
    // Strength sets how much is kept and how big a change, in noise levels, counts as noise.
    double keep = 1 - 1 / (1 + t_.strength * 0.15);  // 0.13 .. 0.94
    for (int c = 0; c < 4; c++) {
        for (int b = 0; b < 8; b++) {
            const double lo = noise_[c >> 1][c & 1][b] * (1 + t_.strength / 60.0) / sqrt(1 + 1 / most_[c >> 1][c & 1][b]), hi = lo * 2 + 2;  // noise_ has the average's own in it
            for (int i = 0; i < 256; i++)
                keepLut_[c >> 1][c & 1][b][i] = (uint8_t)(255 * (i <= lo ? keep : i >= hi ? 0 : keep * (hi - i) / (hi - lo)) + 0.5);
        }
    }
    keepTop_ = keepLut_[0][0][0][0];
    offRows_ = 0;
    for (int b = 0; b < 8; b++) {
        const float g = (noise_[0][0][b] + noise_[1][1][b]) / 2, r = noise_[0][1][b], bl = noise_[1][0][b], mix = sqrtf(0.52f * g * g + 0.24f * (r * r + bl * bl));
        for (int c = 0; c < 4; c++) pooled_[c >> 1][c & 1][b] = noise_[c >> 1][c & 1][b] / mix / 80 * 1.3f / sharedOf_[c >> 1][c & 1];  // 25 pixels have a fifth of one's noise; 1.3: tuned (eyetest ghost)
    }
    findLifted(true);
    for (int i = 0; i <= kMostFrames * 8; i++) ageScale_[i] = sqrtf(1 / (1 + 8.0f / (std::max)(i, 8)));
    cell_.resize((size_t)80 * (w_ / 2 + 20));
    planes_.resize((size_t)(w_ / 2 + 64) * 3 * h_), near_.resize((size_t)(w_ / 2 + 64) * 4 * 25);
    for (auto &row : nearAt_) for (int &v : row) v = -100;
    // The noise the filter leaves, a share of what it found; between two brightness steps, between their levels.
    const double part = t_.strength / 50.0;
    for (int i = 0; i < 256; i++) {
        const double at = (std::min)((std::max)((from_[i] - 16) / 32.0, 0.0), 7.0), steep = steeper_[i];
        const int b = (std::min)((int)at, 6);
        auto level = [&](int r, int c) { return steep * (noise_[r][c][b] + (noise_[r][c][b + 1] - noise_[r][c][b]) * (at - b)); };
        // 0.35 and 2 (was 1 and 4, 31 December): neighbours that are less alike took more real colour away than noise. Photographs, noise 14:
        // colour error 8 % less in a still picture and 4 % less in a moving one, and brightness gains too.
        alikeG_[i] = (short)(2 + 0.35 * part * (std::max)(level(0, 0), level(1, 1)));
        alikeC_[0][i] = (short)(std::min)(4080.0, 8 * (2 + 2 * part * level(0, 1))), alikeC_[1][i] = (short)(std::min)(4080.0, 8 * (2 + 2 * part * level(1, 0)));
    }
    // patches(): two times the noise is what 36 pixels differ by when they show the same; from 1.9 times more on they don't count.
    for (int i = 0; i < 256; i++) {
        const double at = (std::min)((std::max)((i - 16) / 32.0, 0.0), 7.0);
        const int b = (std::min)((int)at, 6);
        double v = 0;
        for (const auto &row : noise_) for (const auto &n : row) { const double l = kSigma * (n[b] + (n[b + 1] - n[b]) * (at - b)); v += l * l * 9; }
        patchNoise_[i] = (uint16_t)(std::min)(2 * v, 65535.0), patchScale_[i] = (uint16_t)(std::min)(256 * 65536 / (1.92 * (std::max)(v, 0.36)), 65535.0);
        patchGrain_[i] = (uint16_t)(0.7 * sqrt(v / 36) * 256);
    }
    memset(hist_, 0, sizeof hist_);
}

// A picture is made in steps, each of which needs only rows the one before has done. That is also how several cores share it: each takes the
// next kBite rows of whichever step has them, the last steps first, so they follow each other down the same picture and it comes out the very same.
int Processor::step(int k, const uint8_t *bayer, int ready) {
    const int h = h_;
    if (k == 0) {  // what the camera and the lamps did to the frame
        // At 640 x 480 and 120 fps a pixel in a hundred comes out full where it should be from code 135 up (28 December), at 100 fps and at 320 x 240 hardly one.
        if (early_) {
            mended_.resize((size_t)w_ * h);
            for (; mendedRows_ < ready; mendedRows_++) {
                const uint8_t *in = bayer + (size_t)mendedRows_ * w_;
                uint8_t *to = mended_.data() + (size_t)mendedRows_ * w_;
                memcpy(to, in, w_);
                for (int x = 0; x < w_; x += 16) for (int m = _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(in + x)), _mm_set1_epi8(-1))), i = 0; m; m >>= 1, i++)
                    if (m & 1 && x + i > 1 && x + i < w_ - 2) to[x + i] = lone(in + x + i);
            }
            bayer = mended_.data();
        }
        if (banding_) {  // first, so the noise filter doesn't take the moving bands for motion
            if (ready > debanded_) deband(bayer, debanded_, ready), debanded_ = ready;
            if (ready == h) {
                for (double &v : strips_) v /= 64.0 * (w_ / LampLight::X) * (h_ / LampLight::S) / 2;
                lamps_[turn_ == Camera::kShort].frame(strips_.data()), lastId_[turn_ == Camera::kShort] = id_;
            }
            bayer = clean_.data();
        }
        if (turn_) {
            ready &= ~1;
            if (ready > merged_) wide ? mergeAvx2(bayer, merged_, ready) : mergeSse2(bayer, merged_, ready), merged_ = ready;
            if (merged_ == h) mergedAll();
            bayer = both_.data();
        }
        if (blackUnsure[1] > 0 && !turn_ && ready > dimRows_) {  // shortcut: with two exposures, whose colours may differ in gain, black stays as it is; find it in the long one if somebody sees a tint
            addDims(bayer, dimRows_, ready), dimRows_ = ready;
            if (ready == h) findBlack();
        }
        if (!t_.denoise) return ready;
        if (starts_) {  // first frame: the average starts here, so it passes unchanged
            if (ready < h) return 0;
            for (size_t i = 0; i < state_.size(); i++) state_[i] = (uint16_t)(bayer[i] << 8);
            starts_ = false;
        }
        if (wide) steadyRowsAvx2(bayer, ready); else steadyRowsSse2(bayer, ready);
        return ready;
    }
    bayer = turn_ ? both_.data() : banding_ ? clean_.data() : early_ ? mended_.data() : bayer;
    if (k == 1) {
        if (!t_.denoise) { widen(bayer, widened_, ready); return widened_ = ready; }
        const int upTo = ready == h ? h : ready - 2;  // a row needs the two below it
        if (upTo > denoised_) denoise(steady_.data(), denoised_, upTo), denoised_ = upTo;
        return denoised_;
    }
    if (k == 2) {
        if (t_.denoise) {
            if (wide) patchesAvx2(bayer, ready); else patchesSse2(bayer, ready);
            if (wide) colourAvx2(calmed_); else colourSse2(calmed_);
            ready = coloured_;
        }
        if (t_.shading) {  // after the noise filter, so its noise level is measured unscaled
            if (ready > shaded_) shade(shaded_, ready);
            shaded_ = ready;
        }
        if (w_ == 320) place(ready), ready = placedRows_;
        return ready;
    }
    // A source row pair needs one row below it too, five for the sharp demosaic and more for LumaSharpen (except at the bottom).
    while (nextPair_ < h && (nextPair_ + (t_.sharp ? 7 : 2) + t_.sharpen < ready || ready == h)) {
        pair(nextPair_);
        nextPair_ += 2;
    }
    if (nextPair_ >= h) findLevels();
    return nextPair_;
}

void Processor::mergedAll() {
    seen_[turn_ == Camera::kShort].whole = true;
    if (turn_ == Camera::kShort && cellsSeen_) {
        int i = 71;
        for (int n = 0; i > 0 && (n += above_[i]) * 2000 <= cellsSeen_;) i--;  // a small lamp may burn out
        brightest_ = (std::min)(1 + i / 10.0f, 8.0f), cellsSeen_ = 0;
        if (tinted_ > 100) for (int c = 1; c < 3; c++) tint_[c] += 0.1f * ((float)(std::min)((std::max)(tints_[c] / (std::max)(tints_[0], 1.0), 0.25), 4.0) - tint_[c]);
    }
    if (!logs_.empty()) findBase(), logs_.clear();
    if (turn_ == Camera::kShort && pairs_ && !blackKnown_ && darks_ <= 500) blackKnown_ = 1;  // nothing dark to learn from, or to spoil
    if (darks_ > 500) {
        const float part = turn_ == Camera::kShort ? 1.0f / (std::min)(++blackKnown_, 10) : 0.1f;
        for (int r = 0; r < 2; r++) for (int c = 0; c < 2; c++) black_[r][c] = (std::min)((std::max)(black_[r][c] + part * darker_[r][c] / darks_, -2048.0f), 2048.0f);  // blue at 100 fps: 1200 (30 December)
        darks_ = 0;
    }
}

// Does what there is to do up to row `goal`. who: 0 is the thread that called rows(), which stays until all of it is done.
void Processor::work(const uint8_t *bayer, int goal, int who) {
    for (;;) {
        const long was = ticks_;
        bool did = false;
        for (int k = kSteps - 1; k >= 0 && !did; k--) {
            Step &s = steps_[k];
            auto there = [&] { return k ? steps_[k - 1].done.load(std::memory_order_acquire) : goal; };
            if (s.busy.load(std::memory_order_relaxed) || there() <= s.seen.load(std::memory_order_relaxed) || s.busy.exchange(true, std::memory_order_acquire)) continue;
            const int from = s.seen.load(std::memory_order_relaxed), to = (std::min)(there(), from + kBite);
            if (did = to > from) s.done.store(step(k, bayer, to), std::memory_order_release), s.seen.store(to, std::memory_order_release);
            s.busy.store(false, std::memory_order_release);
            if (ticks_++; waiting_) WakeByAddressAll(&ticks_);
        }
        if (did) continue;
        int first = 0;  // the first step with something left; those before it have nothing more to give
        while (first < kSteps && steps_[first].seen.load(std::memory_order_acquire) == (first ? steps_[first - 1].done.load(std::memory_order_acquire) : goal)) first++;
        if (kSteps - first <= who) return;  // no more work than others can do
        for (int i = 0; i < 50 && ticks_ == was; i++) _mm_pause();  // some 2 us; to be woken takes 10
        waiting_++;
        long now = was;
        if (ticks_ == was) WaitOnAddress(&ticks_, &now, sizeof now, INFINITE);  // not SwitchToThread: that lets any other program run for milliseconds
        waiting_--;
    }
}

bool Processor::rows(const uint8_t *bayer, int ready) {
    const int goal = (std::min)(ready, h_), behind = goal - steps_[0].seen.load(std::memory_order_relaxed);
    const int others = behind < kBehind ? 0 : (std::min)(helpers, behind / kBehind);
    if (others) crew_.start(others, [=](int who) { work(bayer, goal, who); });
    work(bayer, goal, 0);
    if (others) crew_.finish();
    return nextPair_ >= h_;
}

int Processor::helpers = (std::min)((int)std::thread::hardware_concurrency() / 2, 2);

// Threads that wait for work. They stand in line with the one they help: what is late without them is late.
void Crew::start(int n, std::function<void(int)> job) {
    job_ = std::move(job), open_ = true;
    for (int i = 0; i < n; i++) {
        if ((int)threads_.size() == i) {
            if (!wake_[i] && !(wake_[i] = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return;
            try { threads_.emplace_back([this, i] {
                DWORD task = 0;
                const HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &task);
                while (WaitForSingleObject(wake_[i], INFINITE), !quit_) {
                    inside_++;
                    if (open_) job_(i + 1);
                    if (!--inside_) WakeByAddressAll(&inside_);
                }
                if (mm) AvRevertMmThreadCharacteristics(mm);
            }); } catch (const std::exception &) { return; }  // no more threads to be had: the one that asks does it alone
        }
        SetEvent(wake_[i]);
    }
}

void Crew::finish() {
    open_ = false;
    for (long n; (n = inside_);) WaitOnAddress(&inside_, &n, sizeof n, INFINITE);
}

Crew::~Crew() {
    quit_ = true;
    for (size_t i = 0; i < threads_.size(); i++) SetEvent(wake_[i]), threads_[i].join();
    for (HANDLE w : wake_) if (w) CloseHandle(w);
}

// Source rows sy, sy+1 to two output rows (flip swaps and mirrors them vertically).
void Processor::pair(int sy) {
    const int w = w_, h = h_;
    const Tables &t = t_;
    uint16_t *l0 = lines_.data(), *l1 = l0 + w * 3;
    if (!t.sharpen) line(sy, t.flip ? l1 : l0), line(sy + 1, t.flip ? l0 : l1);
    else {
        for (; lined_ < (std::min)(h, sy + 2 + t.sharpen); lined_++) {
            uint16_t *row = &lines_[(size_t)w * 3 * (2 + (lined_ & 7))], *l = &lumas_[(size_t)(lined_ & 7) * (w + 16) + 8];
            line(lined_, row);
            const __m128i kr = _mm_set1_epi16(13933), kg = _mm_set1_epi16((short)46871), kb = _mm_set1_epi16(4732);  // SweetFX's luma: 0.2126, 0.7152 and 0.0722
            for (int x = 0; x < w; x += 8)
                _mm_storeu_si128((__m128i *)(l + x), _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_mulhi_epu16(load8(row + 2 * w + x), kr), _mm_mulhi_epu16(load8(row + w + x), kg)), _mm_mulhi_epu16(load8(row + x), kb)), 3));
            l[-1] = l[-2] = l[0], l[w] = l[w + 1] = l[w - 1];
        }
        for (int k = 0; k < 2; k++) wide ? sharpenAvx2(sy + k, k ^ (int)t.flip ? l1 : l0) : sharpenSse2(sy + k, k ^ (int)t.flip ? l1 : l0);
    }
    const int oy = t.flip ? h - 2 - sy : sy;  // l0 is output row oy, l1 is oy + 1
    if (oy < cut_ || oy >= h - cut_) return;
    const int rows = h - 2 * cut_, to = oy - cut_;  // written: how many, and where these two go
    const int left = side_, right = w - side_, cols = right - left;
    uint8_t *out = out_;
    const __m128i zero = _mm_setzero_si128(), all = _mm_set1_epi8(-1);
    auto bytes = [&](const uint16_t *l, __m128i d) {  // 16 of them
        return _mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(load8(l), _mm_unpacklo_epi8(d, zero)), 8), _mm_srli_epi16(_mm_add_epi16(load8(l + 8), _mm_unpackhi_epi8(d, zero)), 8));
    };
    if (f_ == Format::RGB24) {
        for (int k = 0; k < 2; k++) {
            const int row = oy + k;
            const uint16_t *l = k ? l1 : l0;
            uint8_t *o = out + (size_t)(bottomUp_ ? rows - 1 - to - k : to + k) * cols * 3;
            for (int x = left; x < right; x += 16, o += 48) {
                const __m128i d = load8(kBlueNoise[row & 63] + (x & 63)), b = bytes(l + x, d), g = bytes(l + w + x, _mm_xor_si128(d, all)), r = bytes(l + 2 * w + x, d);
                if (!shuffles) {
                    alignas(16) uint8_t c[3][16];
                    _mm_store_si128((__m128i *)c[0], b), _mm_store_si128((__m128i *)c[1], g), _mm_store_si128((__m128i *)c[2], r);
                    for (int i = 0; i < 16; i++) o[3 * i] = c[0][i], o[3 * i + 1] = c[1][i], o[3 * i + 2] = c[2][i];
                    continue;
                }
                const __m128i b0 = _mm_unpacklo_epi8(b, g), b1 = _mm_unpackhi_epi8(b, g), r0 = _mm_unpacklo_epi8(r, zero), r1 = _mm_unpackhi_epi8(r, zero);
                auto pack = [](__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1)); };
                const __m128i p0 = pack(_mm_unpacklo_epi16(b0, r0)), p1 = pack(_mm_unpackhi_epi16(b0, r0)), p2 = pack(_mm_unpacklo_epi16(b1, r1)), p3 = pack(_mm_unpackhi_epi16(b1, r1));
                _mm_storeu_si128((__m128i *)o, _mm_or_si128(p0, _mm_slli_si128(p1, 12)));
                _mm_storeu_si128((__m128i *)(o + 16), _mm_or_si128(_mm_srli_si128(p1, 4), _mm_slli_si128(p2, 8)));
                _mm_storeu_si128((__m128i *)(o + 32), _mm_or_si128(_mm_srli_si128(p2, 8), _mm_slli_si128(p3, 4)));
            }
        }
        return;
    }
    if (wide) yuvAvx2(l0, oy); else yuvSse2(l0, oy);
}

} // namespace ps3eye
