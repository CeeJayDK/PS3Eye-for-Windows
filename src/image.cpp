#include "image.h"
#include "bluenoise.h"
#include "ps3eye.h"
#include <tmmintrin.h>
#include <intrin.h>
#include <assert.h>
#include <math.h>
#include <string.h>
#include <algorithm>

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
    assert(w % 16 == 0 && w <= 640);
    w_ = w, h_ = h, cut_ = 0;
    if (!lift_) setLift(1);
    state_.clear(), state_.shrink_to_fit(), age_.clear(), age_.shrink_to_fit(), drift_.clear(), drift_.shrink_to_fit();  // the noise filter's and shading's memory comes when switched on
    filtered_.clear(), filtered_.shrink_to_fit();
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
    const int cut = cut_;
    if (w_) configure(w_, h_), cut_ = cut;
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
    liftLut_[kFineN] = liftLut_[kFineN - 1];
    for (int i = 0, k = 0; i < 256; i++) {
        while (k < kFineN - 1 && liftLut_[k] < i * 256 - 128) k++;
        const int a = (std::max)(k - 64, 0), b = (std::min)(k + 64, kFineN - 1);
        from_[i] = (uint8_t)(k >> 4), steeper_[i] = (liftLut_[b] - liftLut_[a]) / 16.0f / (b - a);
    }
}

void Processor::liftRow(const uint16_t *in, uint16_t *out) const {
    for (int x = 0; x < w_; x += 8) {
        const __m128i v = load8(in + x), f = _mm_and_si128(v, _mm_set1_epi16(15)), g = _mm_sub_epi16(_mm_set1_epi16(16), f);
        alignas(16) uint16_t i[8];
        _mm_store_si128((__m128i *)i, _mm_srli_epi16(v, 4));
        auto two = [&](int k) { int p; memcpy(&p, liftLut_ + i[k], 4); return _mm_cvtsi32_si128(p); };  // this step and the next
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
        const int g = (int)lround(65536 / (1 + mean));
        for (int v = 0; v < 256; v++) lut[v] = fine.of[(std::min)((std::max)(blackIn + (int)(((int64_t)(light.of[v] - blackIn) * g + 32768) >> 16), 0), 16384)];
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

// Local tone mapping: one curve for the whole picture can only show a window's detail by taking it from the rest. The picture's base (what is
// left without detail, but with its strong edges, so that there are no halos: He's guided filter) is squeezed where it is bright, all
// colours of a cell alike, so a blue sky stays blue, and the detail on it is kept, a little stronger. With nothing over white it does nothing.
// shortcut: the base is the last frames', so what moves fast is a few frames late in it
void Processor::even(int16_t *upper, int16_t *lower, int y) {
    const int size = w_ / 80, rows = (int)logs_.size() / 80, cells = w_ / 2, at = (std::min)(y / size, rows - 1);
    float *sum = logs_.data() + (size_t)at * 80, *sq = squares_.data() + (size_t)at * 80;
    alignas(16) float by[324], add[324];  // the base's line, between the blocks' centres
    const bool on = based_ && squeeze_ < 0.999f;
    if (on) {
        const float fy = (std::min)((std::max)((y + 1.0f) / size - 0.5f, 0.0f), rows - 1.001f);
        const int y0 = (int)fy;
        float line[2][81];
        for (int i = 0; i < 80; i++) {
            const size_t j = (size_t)y0 * 80 + i;
            line[0][i] = baseBy_[j] + (baseBy_[j + 80] - baseBy_[j]) * (fy - y0), line[1][i] = baseAt_[j] + (baseAt_[j + 80] - baseAt_[j]) * (fy - y0);
        }
        line[0][80] = line[0][79], line[1][80] = line[1][79];
        const int per = size / 2;
        for (int x = 0; x < cells; x++) {
            const int i = (std::max)(2 * x + 1 - per, 0) / (2 * per);
            const float f = (std::max)((2 * x + 1 - per) / (2.0f * per) - i, 0.0f);
            by[x] = line[0][i] + (line[0][i + 1] - line[0][i]) * f, add[x] = line[1][i] + (line[1][i + 1] - line[1][i]) * f;
        }
    }
    const __m128i ones = _mm_set1_epi16(1), low = _mm_set1_epi32(0x7fffff), one = _mm_set1_epi32(0x3f800000);
    const __m128 from = _mm_set1_ps(log2f(kEvenFrom)), less = _mm_set1_ps(squeeze_ - 1), more = _mm_set1_ps(0.35f * (1 - squeeze_)), zero = _mm_setzero_ps(), unit = _mm_set1_ps(1);
    alignas(16) float l4[4];
    for (int x = 0; x < cells; x += 4) {
        __m128i a = _mm_loadu_si128((const __m128i *)(upper + 2 * x)), b = _mm_loadu_si128((const __m128i *)(lower + 2 * x));
        const __m128 light = _mm_max_ps(_mm_mul_ps(_mm_cvtepi32_ps(_mm_add_epi32(_mm_madd_epi16(a, ones), _mm_madd_epi16(b, ones))), _mm_set1_ps(0.25f)), _mm_set1_ps(16));
        const __m128i bits = _mm_castps_si128(light);
        const __m128 m = _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(bits, low), one));  // log2 to 0.01: the exponent, and a parabola for the rest
        const __m128 l = _mm_add_ps(_mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(bits, 23), _mm_set1_epi32(127))), _mm_sub_ps(_mm_mul_ps(m, _mm_sub_ps(_mm_set1_ps(2), _mm_mul_ps(m, _mm_set1_ps(1 / 3.0f)))), _mm_set1_ps(5 / 3.0f)));
        _mm_store_ps(l4, l);
        for (int i = 0; i < 4; i++) { const int j = 2 * (x + i) / size; sum[j] += l4[i], sq[j] += l4[i] * l4[i]; }
        if (!on) continue;
        const __m128 base = _mm_add_ps(_mm_mul_ps(_mm_load_ps(by + x), l), _mm_load_ps(add + x)), over = _mm_max_ps(_mm_sub_ps(base, from), zero);
        if (!_mm_movemask_ps(_mm_cmpgt_ps(over, zero))) continue;
        const __m128 d = _mm_max_ps(_mm_min_ps(_mm_add_ps(_mm_mul_ps(over, less), _mm_mul_ps(_mm_mul_ps(_mm_min_ps(over, unit), more), _mm_sub_ps(l, base))), unit), _mm_set1_ps(-4));
        const __m128 up = _mm_add_ps(d, _mm_set1_ps(8));  // 2 to the power of d
        const __m128i whole = _mm_cvttps_epi32(up);
        const __m128 f = _mm_sub_ps(up, _mm_cvtepi32_ps(whole));
        const __m128 gain = _mm_mul_ps(_mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(whole, _mm_set1_epi32(127 - 8)), 23)), _mm_add_ps(unit, _mm_mul_ps(f, _mm_add_ps(_mm_set1_ps(0.6565f), _mm_mul_ps(f, _mm_set1_ps(0.3435f))))));
        const __m128 g0 = _mm_unpacklo_ps(gain, gain), g1 = _mm_unpackhi_ps(gain, gain);
        for (int16_t *row : {upper + 2 * x, lower + 2 * x}) {
            const __m128i v = _mm_loadu_si128((const __m128i *)row), s = _mm_srai_epi16(v, 15);
            _mm_storeu_si128((__m128i *)row, _mm_packs_epi32(_mm_cvtps_epi32(_mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(v, s)), g0)), _mm_cvtps_epi32(_mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(v, s)), g1))));
        }
    }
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

void Processor::merge(const uint8_t *bayer, int from, int to) {
    const int w = w_, k = turn_ == Camera::kShort;
    Seen &now = seen_[k];
    const Seen &other = seen_[!k], &lng = seen_[0];
    const float ls = seen_[1].counts, ll = lng.counts;
    const __m128 share = _mm_set1_ps(pairs_ ? (k ? ll : ls) / (ll + ls) : 0), one = _mm_set1_ps(1), zero = _mm_setzero_ps();
    const __m128 full = _mm_set1_ps(lng.full), slope = _mm_set1_ps(1.0f / (std::max)(lng.full - lng.fade, 1));
    const __m128i ones = _mm_set1_epi16(1), blown = _mm_set1_epi16((short)(here_[0][254] - 1)), dim = _mm_set1_epi16((short)(here_[0][254] * (early_ ? 0.1f : 0.25f)));
    const int turn = frame_ * 39 & 63;
    alignas(16) int16_t mix[2][640];
    float apart[324];
    for (int y = from; y < to; y += 2) {
        int16_t *c[2];
        const int16_t *p[2];
        for (int r = 0; r < 2; r++) {
            const uint8_t *in = bayer + (size_t)(y + r) * w;
            c[r] = now.light.data() + (size_t)(y + r) * w, p[r] = other.light.data() + (size_t)(y + r) * w;
            const int more[2] = {k ? (int)lroundf(black_[r][0]) : 0, k ? (int)lroundf(black_[r][1]) : 0};
            const int16_t *even = here_[r ? 2 : 0], *odd = here_[r ? 0 : 1];
            for (int x = 0; x < w; x += 2) c[r][x] = (int16_t)(even[in[x]] + more[0]), c[r][x + 1] = (int16_t)(odd[in[x + 1]] + more[1]);
        }
        const bool learn = (y >> 1) % 4 == 0;
        const int most = (int)((blackKnown_ ? 26 : 200) * quiet_[0]);  // two and a half standard deviations of a pixel: more is something else
        auto l_ = [&](int r) { return k ? p[r] : c[r]; };
        auto s_ = [&](int r) { return k ? c[r] : p[r]; };
        if (k) {
            const uint8_t *upper = bayer + (size_t)y * w, *lower = upper + w;
            for (int x = 0; x < w; x += 2) {
                const int most = (std::max)((std::max)(upper[x], upper[x + 1]), (std::max)(lower[x], lower[x + 1]));
                if (most > 240) rebuild(upper + x, lower + x, c[0] + x, c[1] + x);
                else if (learn && (early_ ? most > 135 && most < 163 : most > 200)) tints_[0] += (c[0][x] + c[1][x + 1]) / 2.0, tints_[1] += c[0][x + 1], tints_[2] += c[1][x], tinted_++;
            }
        }
        if (k && learn) for (int x = 0; x < w; x += 2) {
            const int most = (std::max)((std::max)(c[0][x], c[0][x + 1]), (std::max)(c[1][x], c[1][x + 1]));
            cellsSeen_++, above_[(std::min)((std::max)((most - kWhite) * 10 + kWhite - 1, 0) / kWhite, 71)]++;
        }
        if (pairs_) {  // how much every cell differs, one more on either side
            for (int x = 0; x < w; x += 8) {
                const __m128i d0 = _mm_subs_epi16(load8(p[0] + x), load8(c[0] + x)), d1 = _mm_subs_epi16(load8(p[1] + x), load8(c[1] + x));
                _mm_storeu_ps(apart + 1 + x / 2, _mm_mul_ps(_mm_cvtepi32_ps(_mm_add_epi32(_mm_madd_epi16(d0, ones), _mm_madd_epi16(d1, ones))), _mm_set1_ps(0.25f)));
            }
            apart[0] = apart[1], apart[w / 2 + 1] = apart[w / 2];
        }
        if (pairs_) for (int x = 0; x < w; x += 8) {
            const __m128i c0 = load8(c[0] + x), c1 = load8(c[1] + x), p0 = load8(p[0] + x), p1 = load8(p[1] + x), l0 = k ? p0 : c0, l1 = k ? p1 : c1;
            __m128i m = _mm_max_epi16(l0, l1);
            m = _mm_srai_epi32(_mm_slli_epi32(_mm_max_epi16(m, _mm_srli_epi32(m, 16)), 16), 16);
            const __m128 fits = _mm_min_ps(_mm_max_ps(_mm_mul_ps(_mm_sub_ps(full, _mm_cvtepi32_ps(m)), slope), zero), one);  // 0: blown out in the long one
            const __m128i d0 = _mm_subs_epi16(p0, c0), d1 = _mm_subs_epi16(p1, c1);
            // With a neighbour on either side, or a lone cell's noise passes for something that moved (28 December: dark specks).
            const float *of = apart + 1 + x / 2;
            const __m128 mid = _mm_loadu_ps(of), d = _mm_mul_ps(_mm_add_ps(_mm_add_ps(mid, mid), _mm_add_ps(_mm_loadu_ps(of - 1), _mm_loadu_ps(of + 1))), _mm_set1_ps(0.25f));
            const __m128 off = _mm_max_ps(d, _mm_sub_ps(zero, d));
            alignas(16) int at[4];
            _mm_store_si128((__m128i *)at, _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(l0, ones), _mm_madd_epi16(l1, ones)), 8));
            for (int &a : at) a = (std::min)((std::max)(a, 0), kLevels - 1);
            const __m128 alike = _mm_min_ps(_mm_max_ps(_mm_sub_ps(_mm_set1_ps(2), _mm_mul_ps(off, _mm_setr_ps(per_[at[0]], per_[at[1]], per_[at[2]], per_[at[3]]))), zero), one);
            const __m128 a = _mm_mul_ps(alike, share), part = k ? _mm_mul_ps(a, fits) : _mm_sub_ps(one, _mm_mul_ps(fits, _mm_sub_ps(one, a)));
            __m128i by = _mm_cvtps_epi32(_mm_mul_ps(part, _mm_set1_ps(32767)));
            by = _mm_or_si128(by, _mm_slli_epi32(by, 16));
            auto put = [&](__m128i cur, __m128i was, __m128i diff, int16_t *to16) {
                // Blown out, and it wasn't nearly as bright in the last short one: something bright came in, at least as bright as that. Else
                // the short one is right: at 120 fps the sensor goes from code 180 straight to 255 (28 December), and that would flicker.
                if (!k) {
                    const __m128i most = _mm_and_si128(_mm_cmpgt_epi16(cur, blown), _mm_cmpgt_epi16(dim, was));
                    diff = pick(most, _mm_subs_epi16(_mm_max_epi16(was, cur), cur), diff);
                }
                _mm_store_si128((__m128i *)to16, _mm_add_epi16(cur, _mm_add_epi16(_mm_slli_epi16(_mm_mulhi_epi16(diff, by), 1), _mm_srli_epi16(_mm_mullo_epi16(diff, by), 15))));
            };
            put(c0, p0, d0, mix[0] + x), put(c1, p1, d1, mix[1] + x);
            if (learn) {
                alignas(16) float o[4], f[4];
                _mm_store_ps(o, off), _mm_store_ps(f, fits);
                for (int i = 0; i < 4; i++) if (float &q = quiet_[at[i]]; f[i] == 1) q = (std::max)(q * (o[i] < q ? 1 - 3 / 512.0f : 1 + 1 / 512.0f), 1.0f);
                for (int i = 0; i < 4; i++) if (at[i] < 3) {
                    darks_++;
                    for (int r = 0; r < 2; r++) for (int j = 0; j < 2; j++) { const int v = l_(r)[x + i * 2 + j] - s_(r)[x + i * 2 + j]; darker_[r][j] += (std::min)((std::max)(v, -most), most); }
                }
            }
        }
        if (!pairs_) for (int r = 0; r < 2; r++) memcpy(mix[r], c[r], w * sizeof *c[r]);
        even(mix[0], mix[1], y);
        for (int r = 0; r < 2; r++) {
            const uint8_t *noise = kBlueNoise[(y + r + frame_ * 27) & 63];
            const int16_t *in = mix[r];
            uint8_t *out = both_.data() + (size_t)(y + r) * w;
            for (int x = 0; x < w; x++) out[x] = (uint8_t)((tone_[(std::max)((int)in[x], -kLightBlack) + kLightBlack] + noise[(x + turn) & 63]) >> 8);
        }
    }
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
        const uint8_t *__restrict d = kBlueNoise[(y + frame_ * 27) & 63];  // another one each frame, or the output's dither would add up with it
        const int turn = frame_ * 39 & 63;
        for (int x = 0; x < w_; x++) out[x] = (uint16_t)(in[x] == 255 ? 65280 : (std::max)((in[x] << 8) + d[(x + turn) & 63] - 128, 0));
        liftRow(out, out);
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

// Every row of a frame comes out a little brighter or darker as a whole: 0.08 of a pixel's noise (measured 23 December, lens
// covered), which is seen as faint moving stripes once the pixels' own noise is averaged away. A row's offset is its mean
// difference to the running average, where that is no more than noise (so what moves counts little), taken off again.
// Offsets are the same amount of light in dark and bright parts; the sensor's gamma curve makes them larger codes in the dark.
void Processor::steadyRows(const uint8_t *bayer, int to) {
    const int w = w_;
    for (int y = steadied_; y < to; y++) {
        const uint8_t *in = bayer + (size_t)y * w;
        const uint16_t *st = state_.data() + (size_t)y * w;
        alignas(16) short slope[8], limit[8];  // the gamma curve's, Q4; 8.8
        float noise = 0;
        for (int b = 0; b < 8; b++) {
            slope[b] = (short)kSlope[b], limit[b] = (short)((noise_[y & 1][0][b] + noise_[y & 1][1][b]) * 256);  // 2 noise levels, at most 30720
            noise += limit[b] / (512.0f * kSlope[b] * 8);  // codes per unit of slope
        }
        const __m128i zero = _mm_setzero_si128();
        __m128i sums = zero, norms = zero;  // at most 640 x 54 x 30720
        for (int x = 0; x < w; x += 8) {
            const __m128i s = load8(st + x), c = _mm_unpacklo_epi8(zero, _mm_loadl_epi64((const __m128i *)(in + x)));
            const Bins b = binsOf(_mm_srli_epi16(s, 13));
            const __m128i l = from8(limit, b), k = from8(slope, b), up = _mm_subs_epu16(c, s), down = _mm_subs_epu16(s, c);
            const __m128i d = _mm_sub_epi16(_mm_sub_epi16(up, _mm_subs_epu16(up, l)), _mm_sub_epi16(down, _mm_subs_epu16(down, l)));
            sums = _mm_add_epi32(sums, _mm_madd_epi16(d, k)), norms = _mm_add_epi32(norms, _mm_madd_epi16(k, k));
        }
        auto all = [](__m128i v) { v = _mm_add_epi32(v, _mm_shuffle_epi32(v, 0x4E)); return _mm_cvtsi128_si32(_mm_add_epi32(v, _mm_shuffle_epi32(v, 0xB1))); };
        const int sum = all(sums), norm = all(norms);
        const float most = 0.25f * noise, off = sum / (norm * 256.0f) * 0.8f, o = (std::min)((std::max)(off, -most), most);
        // The part of a code that is left over is spread over the pixels, else small offsets would be lost,
        // differently in each frame, so that the average has no pattern of it: the lift would show it.
        alignas(16) short take[8];
        for (int b = 0; b < 8; b++) take[b] = (short)(int)(o * slope[b] * 256);
        uint8_t *out = &steady_[(size_t)y * w];
        const short from = (short)(y * 89 + frame_ * 97);
        __m128i spread = _mm_add_epi16(_mm_set1_epi16(from), _mm_mullo_epi16(_mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7), _mm_set1_epi16(151)));
        for (int x = 0; x < w; x += 8, spread = _mm_add_epi16(spread, _mm_set1_epi16(8 * 151))) {
            const __m128i v = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(in + x)), zero), t = from8(take, binsOf(_mm_srli_epi16(v, 5)));
            __m128i n = _mm_adds_epu16(_mm_subs_epu16(_mm_slli_epi16(v, 8), _mm_max_epi16(t, zero)), _mm_max_epi16(_mm_sub_epi16(zero, t), zero));
            n = _mm_sub_epi16(n, _mm_subs_epu16(n, _mm_set1_epi16((short)(254 * 256))));
            n = pick(_mm_cmpeq_epi16(v, _mm_set1_epi16(255)), _mm_set1_epi16((short)(255 * 256)), n);
            n = _mm_srli_epi16(_mm_add_epi16(n, _mm_and_si128(spread, _mm_set1_epi16(255))), 8);
            _mm_storel_epi64((__m128i *)(out + x), _mm_packus_epi16(n, n));
        }
    }
    steadied_ = to;
}

// How much each test for motion counts, found with eyetest ghost and a recording of a dark room: the 5 x 5 mean of this frame, the
// same over the last frames (kSlowPart new per frame), and the pixel alone. kOff, in noise levels, makes the means decide sharply.
static const float kPool = 1.1f, kSlow = 3.3f, kAlone = 0.83f, kSlowPart = 0.35f, kOff = 1.9f;
void Processor::denoise(const uint8_t *bayer, int from, int to) {
    const int w = w_, h = h_;
    int32_t *d = diff_.data() + 4, *hc = hist8_.data(), *sp = spat_.data();
    for (int y = from; y < to; y++) {
        const float (*noise)[8] = noise_[y & 1];
        short widen[2][8];  // half a noise level, 8.8
        short within[2][8];
        for (int b = 0; b < 8; b++) {
            for (int c = 0; c < 2; c++) widen[c][b] = (short)(noise[c][b] * 128), within[c][b] = (short)(noise[c][b] * 3);
        }
        const uint8_t *lut = keepLut_[y & 1][0][0];
        uint32_t *counts = hist_[y & 1][0][0];
        const uint8_t *in = bayer + (size_t)y * w;
        const uint8_t *up = bayer + (size_t)(y >= 2 ? y - 2 : y + 2) * w, *dn = bayer + (size_t)(y + 2 < h ? y + 2 : y - 2) * w;
        uint16_t *st = state_.data() + (size_t)y * w;
        uint16_t *age = age_.data() + (size_t)y * w;
        float parts[2][8];
        for (int b = 0; b < 16; b++) parts[b >> 3][b & 7] = 1 / most_[y & 1][b >> 3][b & 7];
        const Halves noises(noise), pooled(pooled_[y & 1]), frames(most_[y & 1]), least(parts);
        short *drift = drift_.data() + (size_t)y * w;
        uint16_t *out = filtered_.data() + (size_t)y * w;
        const __m128i zero = _mm_setzero_si128();
        for (; offRows_ <= (std::min)(y + 2, h - 1); offRows_++) {
            const uint8_t *__restrict i8 = bayer + (size_t)offRows_ * w;
            const uint16_t *__restrict s16 = state_.data() + (size_t)offRows_ * w;
            short *__restrict o = off_.data() + (size_t)(offRows_ & 7) * (w + 8);
            for (int x = 0; x < w; x++) o[x] = (short)((i8[x] << 4) - (s16[x] >> 4));
        }
        short pool[640 + 8], *pl = pool + 2;  // five rows' sum
        {
            const short *__restrict o[5];
            for (int k = 0; k < 5; k++) { const int r = y + k - 2; o[k] = off_.data() + (size_t)((r < 0 ? -r : r >= h ? 2 * (h - 1) - r : r) & 7) * (w + 8); }
            for (int x = 0; x < w; x++) pl[x] = (short)(o[0][x] + o[1][x] + o[2][x] + o[3][x] + o[4][x]);
            pl[-1] = pl[1], pl[-2] = pl[2], pl[w] = pl[w - 2], pl[w + 1] = pl[w - 3];
        }
        int x = 0;
        while (x < w) {
            if (x >= 2 && x + 10 <= w) {  // eight pixels: the same sums as below
                auto load = [&](const uint8_t *q) { return _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)q), zero); };
                const __m128i hist = load8(st + x);
                const Bins bins = binsOf(_mm_srli_epi16(hist, 13));
                const __m128i limit = from8(within, bins), wid = from8(widen, bins);
                const __m128i c = load(in + x);
                const __m128i n[8] = {load(up + x - 2), load(up + x), load(up + x + 2), load(in + x - 2), load(in + x + 2), load(dn + x - 2), load(dn + x), load(dn + x + 2)};
                __m128i sum = c, cnt = _mm_set1_epi16(1), all = c;
                __m128i sq[2] = {_mm_unpacklo_epi16(c, zero), _mm_unpackhi_epi16(c, zero)};
                sq[0] = _mm_madd_epi16(sq[0], sq[0]), sq[1] = _mm_madd_epi16(sq[1], sq[1]);
                for (int k = 0; k < 8; k++) {
                    const __m128i e = _mm_sub_epi16(n[k], c), a = _mm_max_epi16(e, _mm_sub_epi16(zero, e)), unlike = _mm_cmpgt_epi16(a, limit);
                    all = _mm_add_epi16(all, n[k]);
                    sum = _mm_add_epi16(sum, _mm_andnot_si128(unlike, n[k]));
                    cnt = _mm_add_epi16(cnt, _mm_andnot_si128(unlike, _mm_set1_epi16(1)));
                    if (k & 1) {
                        const __m128i lo = _mm_unpacklo_epi16(n[k - 1], n[k]), hi = _mm_unpackhi_epi16(n[k - 1], n[k]);
                        sq[0] = _mm_add_epi32(sq[0], _mm_madd_epi16(lo, lo)), sq[1] = _mm_add_epi32(sq[1], _mm_madd_epi16(hi, hi));
                    }
                }
                for (int k = 0; k < 2; k++) {
                    auto half = [&](__m128i v) { return k ? _mm_unpackhi_epi16(v, zero) : _mm_unpacklo_epi16(v, zero); };
                    const __m128i A = half(all), S = half(sum), N = half(cnt), s = half(hist);
                    // * 256 / 81 as a multiplication by 2^38 / 81, exact below 2^29
                    const __m128i v9 = _mm_slli_epi32(_mm_sub_epi32(_mm_add_epi32(_mm_slli_epi32(sq[k], 3), sq[k]), _mm_madd_epi16(A, A)), 8), by81 = _mm_set1_epi32((int)3393554407u);
                    const __m128i q0 = _mm_srli_epi64(_mm_mul_epu32(v9, by81), 38), q1 = _mm_srli_epi64(_mm_mul_epu32(_mm_srli_epi64(v9, 32), by81), 38);
                    const __m128i var = _mm_slli_epi32(_mm_or_si128(q0, _mm_slli_epi64(q1, 32)), 8);
                    const __m128i sd = _mm_cvttps_epi32(_mm_sqrt_ps(_mm_cvtepi32_ps(var))), mean = divi(_mm_slli_epi32(A, 8), _mm_set1_epi32(9));
                    const __m128i spread = _mm_add_epi32(_mm_srli_epi32(_mm_add_epi32(_mm_slli_epi32(sd, 2), sd), 2), half(wid));
                    const __m128i lo = _mm_sub_epi32(mean, spread), hi = _mm_add_epi32(mean, spread);
                    _mm_storeu_si128((__m128i *)(hc + x + k * 4), pick(_mm_cmplt_epi32(s, lo), lo, pick(_mm_cmpgt_epi32(s, hi), hi, s)));
                    _mm_storeu_si128((__m128i *)(sp + x + k * 4), divi(_mm_slli_epi32(S, 8), N));
                    _mm_storeu_si128((__m128i *)(d + x + k * 4), _mm_sub_epi32(_mm_slli_epi32(half(c), 8), s));
                }
                x += 8;
                continue;
            }
            const int l = x >= 2 ? x - 2 : x + 2, r = x + 2 < w ? x + 2 : x - 2, c = in[x], bin = st[x] >> 13;
            const int n[8] = {up[l], up[x], up[r], in[l], in[r], dn[l], dn[x], dn[r]};
            int sum = c, cnt = 1, all = c, sq = c * c;
            for (int k = 0; k < 8; k++) {
                all += n[k], sq += n[k] * n[k];
                if (abs(n[k] - c) <= within[x & 1][bin]) sum += n[k], cnt++;
            }
            const int var = (9 * sq - all * all) * 256 / 81 * 256;  // 8.8 squared
            const int sd = (int)sqrtf((float)var), mean = all * 256 / 9;
            const int lo = mean - sd * 5 / 4 - widen[x & 1][bin], hi = mean + sd * 5 / 4 + widen[x & 1][bin], s = st[x];
            hc[x] = s < lo ? lo : s > hi ? hi : s;
            sp[x] = sum * 256 / cnt;
            d[x] = c * 256 - s;  // motion is judged against the real history
            x++;
        }
        d[-4] = d[4], d[-3] = d[3], d[-2] = d[2], d[-1] = d[1];
        d[w] = d[w - 2], d[w + 1] = d[w - 1], d[w + 2] = d[w - 4], d[w + 3] = d[w - 3];
        const __m128i div = _mm_set1_epi32(keepTop_ ? keepTop_ : 1), most = _mm_set1_epi32(255);
        for (x = 0; x < w; x += 8) {
            const __m128i light = _mm_srli_epi16(load8(st + x), 13), ages = load8(age + x), drifts = load8(drift + x);
            const Bins bins = binsOf(light);
            __m128 noiseOf[2], pooledOf[2], full[2], leastOf[2], slow[2];
            noises.get(bins, noiseOf), pooled.get(bins, pooledOf), frames.get(bins, full), least.get(bins, leastOf);
            __m128i alone[2], change[2];
            for (int k = 0; k < 2; k++) {
                const int at = x + 4 * k;
                const __m128i a = load8(d + at - 2), b = load8(d + at), c = load8(d + at + 2);
                __m128i ma = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(abs32(a), abs32(c)), _mm_slli_epi32(abs32(b), 1)), 10);  // /4 weights, /256 fixed point
                alone[k] = ma = pick(_mm_cmpgt_epi32(ma, most), most, ma);
                // The mean of 5 x 5 pixels has a fifth of one pixel's noise, so faint changes stand out in it.
                auto row5 = [&](int o) { return _mm_loadl_epi64((const __m128i *)(pl + at + o)); };
                const __m128i ones = _mm_set1_epi16(1);
                const __m128 sum25 = _mm_cvtepi32_ps(_mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(row5(-2), row5(-1)), ones), _mm_madd_epi16(_mm_unpacklo_epi16(row5(1), row5(2)), ones)),
                                                                   _mm_madd_epi16(_mm_unpacklo_epi16(row5(0), zero), ones)));
                // One frame's mean is still too noisy to tell a small change from noise without many false alarms, each of which makes
                // the average younger. Over the last frames noise cancels out and a change doesn't, so there it shows for certain.
                const __m128 past = _mm_cvtepi32_ps(_mm_srai_epi32(k ? _mm_unpackhi_epi16(zero, drifts) : _mm_unpacklo_epi16(zero, drifts), 16));  // sum25 / 4
                slow[k] = _mm_add_ps(past, _mm_mul_ps(_mm_sub_ps(_mm_mul_ps(sum25, _mm_set1_ps(0.25f)), past), _mm_set1_ps(kSlowPart)));
                const __m128 sign = _mm_set1_ps(-0.0f), stands = _mm_max_ps(_mm_mul_ps(_mm_andnot_ps(sign, sum25), _mm_set1_ps(kPool)), _mm_mul_ps(_mm_andnot_ps(sign, slow[k]), _mm_set1_ps(4 * kSlow)));
                // An average that is young is noisy itself, so differences to it say less.
                const __m128 young = _mm_setr_ps(ageScale_[age[at]], ageScale_[age[at + 1]], ageScale_[age[at + 2]], ageScale_[age[at + 3]]);
                const __m128 wide = _mm_sub_ps(_mm_mul_ps(_mm_mul_ps(stands, young), pooledOf[k]), _mm_mul_ps(_mm_set1_ps(kOff), noiseOf[k]));
                change[k] = _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(wide, _mm_mul_ps(_mm_mul_ps(_mm_cvtepi32_ps(ma), young), _mm_set1_ps(kAlone))), _mm_set1_ps(255)));
            }
            // Where in lut and counts: by column, brightness and size.
            const __m128i first = _mm_add_epi16(_mm_slli_epi16(light, 8), _mm_set1_epi32(2048 << 16));
            alignas(16) uint16_t c8[8], k8[8];
            _mm_store_si128((__m128i *)c8, _mm_add_epi16(first, _mm_packs_epi32(alone[0], alone[1])));
            _mm_store_si128((__m128i *)k8, _mm_add_epi16(first, _mm_packs_epi32(change[0], change[1])));
            for (int k = 0; k < 8; k++) counts[c8[k]]++;
            const __m128i kept = _mm_setr_epi16(lut[k8[0]], lut[k8[1]], lut[k8[2]], lut[k8[3]], lut[k8[4]], lut[k8[5]], lut[k8[6]], lut[k8[7]]);
            const __m128i cur = _mm_unpacklo_epi8(zero, _mm_loadl_epi64((const __m128i *)(in + x)));
            __m128i newAge[2], newDrift[2], value[2];
            for (int k = 0; k < 2; k++) {
                auto half = [&](__m128i v) { return _mm_cvtepi32_ps(k ? _mm_unpackhi_epi16(v, zero) : _mm_unpacklo_epi16(v, zero)); };
                // Kalman's idea: the surer the average is, the less a new frame counts. After a movement 1/2, then 1/3 and so on, so the
                // average is calm as soon as it can be; most_ keeps it following slow changes. What moves makes it unsure again.
                // A sure pixel takes the raw sample, sharp; one that moves or is unsure, the spatial estimate.
                const __m128 one = _mm_set1_ps(1), still = _mm_div_ps(half(kept), _mm_cvtepi32_ps(div)), was = _mm_mul_ps(half(ages), _mm_set1_ps(0.125f));
                newDrift[k] = _mm_cvtps_epi32(_mm_mul_ps(slow[k], still));
                const __m128 now = _mm_min_ps(_mm_add_ps(_mm_mul_ps(was, still), one), full[k]), part = _mm_div_ps(one, now);
                newAge[k] = _mm_cvtps_epi32(_mm_mul_ps(now, _mm_set1_ps(8)));
                const __m128 C = half(cur), S = _mm_cvtepi32_ps(load8(sp + x + 4 * k)), limited = _mm_cvtepi32_ps(load8(hc + x + 4 * k));
                // The limits keep what has gone from trailing, but one frame's noise is in them and they cut off fine detail. Where
                // nothing moves, an average of more than 4 frames is let out of them, all the way as it gets older.
                const __m128 out4 = _mm_mul_ps(still, _mm_max_ps(_mm_setzero_ps(), _mm_sub_ps(one, _mm_mul_ps(part, _mm_set1_ps(4)))));
                const __m128 old = _mm_add_ps(limited, _mm_mul_ps(_mm_sub_ps(half(load8(st + x)), limited), out4));
                const __m128 blur = _mm_max_ps(_mm_sub_ps(one, still), _mm_mul_ps(_mm_sub_ps(part, leastOf[k]), _mm_set1_ps(2)));
                const __m128 sample = _mm_add_ps(C, _mm_mul_ps(_mm_sub_ps(S, C), _mm_min_ps(blur, one)));
                value[k] = _mm_cvtps_epi32(_mm_add_ps(old, _mm_mul_ps(_mm_sub_ps(sample, old), part)));
            }
            _mm_storeu_si128((__m128i *)(drift + x), _mm_packs_epi32(newDrift[0], newDrift[1]));
            _mm_storeu_si128((__m128i *)(age + x), _mm_packs_epi32(newAge[0], newAge[1]));
            _mm_storeu_si128((__m128i *)(st + x), clampPack(value[0], value[1]));
        }
        liftRow(st, out);
    }
    if (to == h_) measureNoise();  // for the next frame
}

// Colour noise is what stands out most: white balance makes red or blue two to three times as noisy as green, and each has
// only a quarter of the pixels. The eye sees fine detail in brightness, hardly in colour, so red and blue get their detail
// from the green around them, and only the difference to it is averaged: over the 3 x 3 nearest cells, then over 3 x 3 with
// a gap between, where green is alike (an edge in brightness stops it) and the difference isn't far off (a strongly
// coloured edge does too). No earlier frames are used, so colours can't trail behind what moves.
// In place in filtered_: greens are only read, red and blue only before they are written. Cell row k needs rows to 2k + 8.
void Processor::colour(int ready) {
    const int cw = w_ / 2, ch = h_ / 2, W = cw + 20;
    enum { C, G, T, L, A };  // difference to green (Q3); green; how alike green and difference must be; difference after the first pass
    auto at = [&](int k, int c, int plane) {  // mirrored past the top and bottom
        k = k < 0 ? -k : k >= ch ? 2 * (ch - 1) - k : k;
        return cell_.data() + (size_t)(((k & 7) * 2 + c) * 5 + plane) * W + 4;
    };
    auto pad = [&](short *p) { p[-1] = p[1], p[-2] = p[2], p[cw] = p[cw - 2], p[cw + 1] = p[cw - 3]; };
    // A neighbour that isn't alike counts as the middle one.
    auto average = [&](int k, int c, int plane, int step, short *o) {
        const short *g = at(k, c, G), *t = at(k, c, T), *l = at(k, c, L), *a = at(k, c, plane);
        const short *p[3] = {at(k - step, c, plane), a, at(k + step, c, plane)}, *q[3] = {at(k - step, c, G), g, at(k + step, c, G)};
        for (int x = 0; x < cw; x += 8) {
            auto load = [&](const short *s) { return _mm_loadu_si128((const __m128i *)(s + x)); };
            const __m128i zero = _mm_setzero_si128(), g0 = load(g), a0 = load(a), tg = load(t), tc = load(l);
            __m128i sum = zero;
            for (int n = 0; n < 9; n++) {
                if (n == 4) continue;
                const int dx = (n % 3 - 1) * step;
                const __m128i dg = _mm_sub_epi16(load(q[n / 3] + dx), g0), da = _mm_sub_epi16(load(p[n / 3] + dx), a0);
                const __m128i unlike = _mm_or_si128(_mm_cmpgt_epi16(_mm_max_epi16(dg, _mm_sub_epi16(zero, dg)), tg), _mm_cmpgt_epi16(_mm_max_epi16(da, _mm_sub_epi16(zero, da)), tc));
                sum = _mm_add_epi16(sum, _mm_andnot_si128(unlike, da));
            }
            _mm_storeu_si128((__m128i *)(o + x), _mm_add_epi16(a0, _mm_mulhi_epi16(_mm_add_epi16(sum, _mm_set1_epi16(4)), _mm_set1_epi16(7282))));  // / 9
        }
    };
    alignas(16) short done[2][1024];
    for (int k = coloured_ / 2; k < ch && ready >= (std::min)(2 * k + 9, h_); k++) {
        for (; cells_ <= (std::min)(k + 3, ch - 1); cells_++) {
            const int y = 2 * cells_, w = w_;
            const uint16_t *e = filtered_.data() + (size_t)y * w, *o = e + w, *u = y ? e - w : o, *d = y + 2 < h_ ? o + w : e;  // even row G R, odd row B G
            for (int c = 0; c < 2; c++) {
                short *p = at(cells_, c, C), *g = at(cells_, c, G), *t = at(cells_, c, T);
                short *l = at(cells_, c, L);
                auto even = [](const uint16_t *v) { return _mm_and_si128(load8(v), _mm_set1_epi32(0xFFFF)); };  // v[0], v[2], v[4], v[6]
                auto odd = [](const uint16_t *v) { return _mm_srli_epi32(load8(v), 16); };
                auto cell = [&](int s, int own, int x) { g[x] = (short)((s + 512) >> 10), p[x] = (short)((own * 4 - s + 64) >> 7); };
                for (int x = 0; x < cw; x += 8) {
                    __m128i green[2], rest[2];
                    for (int k = 0; k < 2; k++) {
                        const int i = 2 * x + 8 * k;
                        const __m128i s = c == 0 ? _mm_add_epi32(_mm_add_epi32(even(e + i), even(e + i + 2)), _mm_add_epi32(odd(u + i), odd(o + i)))
                                                 : _mm_add_epi32(_mm_add_epi32(odd(o + i), odd(o + i - 2)), _mm_add_epi32(even(e + i), even(d + i)));
                        green[k] = _mm_srai_epi32(_mm_add_epi32(s, _mm_set1_epi32(512)), 10);
                        rest[k] = _mm_srai_epi32(_mm_add_epi32(_mm_sub_epi32(_mm_slli_epi32(c == 0 ? odd(e + i) : even(o + i), 2), s), _mm_set1_epi32(64)), 7);
                    }
                    _mm_storeu_si128((__m128i *)(g + x), _mm_packs_epi32(green[0], green[1])), _mm_storeu_si128((__m128i *)(p + x), _mm_packs_epi32(rest[0], rest[1]));
                }
                if (c == 0) cell(2 * e[w - 2] + u[w - 1] + o[w - 1], e[w - 1], cw - 1); else cell(2 * o[1] + e[0] + d[0], o[0], 0);  // the picture's edge
                for (int x = 0; x < cw; x++) t[x] = alikeG_[g[x]], l[x] = alikeC_[c][g[x]];
                pad(p), pad(g);
            }
        }
        for (int n = k ? k + 2 : 0; n <= k + 2 && n < ch; n++)
            for (int c = 0; c < 2; c++) average(n, c, C, 1, at(n, c, A)), pad(at(n, c, A));
        for (int c = 0; c < 2; c++) {
            average(k, c, A, 2, done[c]);
            uint16_t *v = filtered_.data() + (size_t)(2 * k + c) * w_;
            const uint16_t *age = age_.data() + (size_t)(2 * k + c) * w_;
            const short *was = at(k, c, C), *a = done[c];
            const __m128i own = _mm_set1_epi32(c == 0 ? (int)0xFFFF0000 : 0xFFFF);
            for (int x = 0; x < cw; x += 8) {
                const __m128i more = _mm_sub_epi16(load8(a + x), load8(was + x)), sign = _mm_srai_epi16(more, 15), v0 = load8(v + 2 * x), v1 = load8(v + 2 * x + 8);
                // The average over time takes colour noise out too, and no detail: from 4 frames on, this does less the older it is.
                auto part = [&](const uint16_t *g) {  // Q11
                    const __m128i a = c == 0 ? _mm_srli_epi32(load8(g), 16) : _mm_and_si128(load8(g), _mm_set1_epi32(0xFFFF));
                    return _mm_cvtps_epi32(_mm_min_ps(_mm_div_ps(_mm_set1_ps(4 * 8 * 2048), _mm_max_ps(_mm_cvtepi32_ps(a), _mm_set1_ps(1))), _mm_set1_ps(2048)));
                };
                auto add = [&](__m128i m, __m128i r, __m128i f) { return _mm_add_epi32(_mm_srai_epi32(_mm_madd_epi16(m, f), 6), c == 0 ? _mm_srli_epi32(r, 16) : _mm_and_si128(r, _mm_set1_epi32(0xFFFF))); };
                const __m128i n = clampPack(add(_mm_unpacklo_epi16(more, sign), v0, part(age + 2 * x)), add(_mm_unpackhi_epi16(more, sign), v1, part(age + 2 * x + 8)));
                _mm_storeu_si128((__m128i *)(v + 2 * x), pick(own, _mm_unpacklo_epi16(n, n), v0)), _mm_storeu_si128((__m128i *)(v + 2 * x + 8), pick(own, _mm_unpackhi_epi16(n, n), v1));
            }
        }
        coloured_ = 2 * k + 2;
    }
}

// The noise's usual course with brightness, dark to bright: measured at gain 16 and 63 in a lit scene.
static const float kNoiseCourse[8] = {1, 1.15f, 1.1f, 0.8f, 0.62f, 0.55f, 0.55f, 0.5f};

// Per colour and brightness: the quietest quarter of the frame's differences (times 1.5: pure noise's median, measured on the
// ghost bench). A brightness that is mostly one moving thing would call motion noise, so each keeps near the usual course
// through the colour's middle level.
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
}

typedef uint16_t Lut[3][Processor::kFineN];
// A row of 16-bit numbers a colour, w and a little more.
struct Row { alignas(16) uint16_t r[640 + 16], g[640 + 16], b[640 + 16]; };

// A demosaiced row in 1/16 codes to the output's 1/256 codes, after the adjustments' curves and the saturation/hue matrix.
// lut null: no curve. Colour 0: the curves only, 1: the matrix too, 2: and vibrance (m[9], Q12).
template <int Colour>
static void finish(Row &in, int w, const Lut *lut, const int *m, uint16_t *__restrict o) {  // o: w numbers of blue, then green, then red
    for (int c = 0; c < 3; c++) {
        uint16_t *v = c == 0 ? in.r : c == 1 ? in.g : in.b, *to = Colour ? v : o + (2 - c) * w;
        if (!lut) {
            for (int x = 0; x < w; x += 8) _mm_storeu_si128((__m128i *)(to + x), _mm_slli_epi16(load8(v + x), 4));
            continue;
        }
        const uint16_t *l = (*lut)[c];
        for (int x = 0; x < w; x++) to[x] = l[v[x]];
    }
    if (!Colour) return;
    const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi16(1), half = _mm_set1_epi32(32768);
    auto two = [](int a, int b) { return _mm_set1_epi32((a & 0xFFFF) | (int)((uint32_t)b << 16)); };
    const __m128i rg[3] = {two(m[0], m[1]), two(m[3], m[4]), two(m[6], m[7])}, b1[3] = {two(m[2], 512), two(m[5], 512), two(m[8], 512)};
    for (int x = 0; x < w; x += 8) {
        const __m128i r = _mm_srli_epi16(load8(in.r + x), 2), g = _mm_srli_epi16(load8(in.g + x), 2), b = _mm_srli_epi16(load8(in.b + x), 2);  // so that the products fit
        const __m128i p0 = _mm_unpacklo_epi16(r, g), p1 = _mm_unpackhi_epi16(r, g), q0 = _mm_unpacklo_epi16(b, one), q1 = _mm_unpackhi_epi16(b, one);
        __m128i c[3];
        for (int k = 0; k < 3; k++) c[k] = clampPack(_mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(p0, rg[k]), _mm_madd_epi16(q0, b1[k])), 10), _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(p1, rg[k]), _mm_madd_epi16(q1, b1[k])), 10));
        if (Colour == 2) {  // SweetFX's: away from grey, by less the more saturated the colour is (not at all when fully)
            const __m128i R = _mm_xor_si128(c[0], kFlip), G = _mm_xor_si128(c[1], kFlip), B = _mm_xor_si128(c[2], kFlip), M = _mm_set1_epi16((short)m[9]);
            const __m128i left = _mm_sub_epi16(_mm_set1_epi16((short)65280), _mm_sub_epi16(_mm_max_epi16(R, _mm_max_epi16(G, B)), _mm_min_epi16(R, _mm_min_epi16(G, B))));
            const __m128i k = _mm_add_epi16(_mm_set1_epi16(4096), _mm_add_epi16(_mm_mulhi_epi16(M, left), _mm_and_si128(_mm_srai_epi16(left, 15), M)));  // left has no sign
            const __m128i a = two(306, 601), z = two(117, 0), round = _mm_set1_epi32(1024 * 32768 + 512);
            const __m128i g0 = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(R, G), a), _mm_madd_epi16(_mm_unpacklo_epi16(B, zero), z)), round), 10);
            const __m128i g1 = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(R, G), a), _mm_madd_epi16(_mm_unpackhi_epi16(B, zero), z)), round), 10);
            const __m128i grey = _mm_xor_si128(_mm_packs_epi32(_mm_sub_epi32(g0, half), _mm_sub_epi32(g1, half)), kFlip);
            const __m128i kl = _mm_mullo_epi16(grey, k), kh = _mm_mulhi_epu16(grey, k), gk0 = _mm_unpacklo_epi16(kl, kh), gk1 = _mm_unpackhi_epi16(kl, kh);
            for (__m128i &v : c) {
                const __m128i l = _mm_mullo_epi16(v, k), h = _mm_mulhi_epu16(v, k), up = _mm_set1_epi32(2048);
                v = clampPack(_mm_add_epi32(g0, _mm_srai_epi32(_mm_add_epi32(_mm_sub_epi32(_mm_unpacklo_epi16(l, h), gk0), up), 12)),
                              _mm_add_epi32(g1, _mm_srai_epi32(_mm_add_epi32(_mm_sub_epi32(_mm_unpackhi_epi16(l, h), gk1), up), 12)));
            }
        }
        for (int k = 0; k < 3; k++) _mm_storeu_si128((__m128i *)(o + (2 - k) * w + x), c[k]);
    }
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

// The sharp demosaic, first half: the green at each red and blue pixel of row y. It is guessed along the row and along the column, and
// the two guesses are weighted by how little green less colour changes in that direction, so an edge is followed and not crossed: "gradient
// based threshold free" (Pekkucuksen and Altunbasak 2010) over 3 pixels of this row and the one above. A guess is what the pixels beside
// it say, bent as the pixel's own colour bends; how much of that bend to take is measured, bent(), where Hamilton and Adams take all.
// From "minimized-Laplacian residual interpolation", MLRI (Kiku, Monno, Tanaka and Okutomi 2014), made cheap: tools/demosaic/compare.py
// has all of them. Needs row y + 4.

// A line of colour less green (or the other way round, by turns), times 32, from x = -3 to w + 2. p: the pixels in 1/8 codes, 3 before to
// 3 after in the direction of the guess. How much of its own bend a pixel takes is the slope of the other colour's bends by its own, over it
// and the two like it beside it in the row.
static void bent(const short *const p[7], int w, short *out, short *work) {
    short *own = work + 16, *both = own + w + 32, *bend = both + w + 32;
    auto add = [](__m128i a, __m128i b) { return _mm_add_epi16(a, b); };
    for (int x = -5; x < w + 5; x += 8) {
        const __m128i m = load8(p[3] + x), o = _mm_sub_epi16(add(m, m), add(load8(p[1] + x), load8(p[5] + x)));
        const __m128i t = _mm_sub_epi16(add(load8(p[2] + x), load8(p[4] + x)), add(load8(p[0] + x), load8(p[6] + x)));  // twice the other's
        const __m128i e = _mm_sub_epi16(t, add(o, o)), o8 = _mm_slli_epi16(o, 3);
        _mm_storeu_si128((__m128i *)(bend + x), o);
        _mm_storeu_si128((__m128i *)(own + x), _mm_mulhi_epi16(o8, add(o, o))), _mm_storeu_si128((__m128i *)(both + x), _mm_mulhi_epi16(o8, add(e, e)));  // in 64 square codes, rounded down
    }
    // The slope less 1, Q15, is 32768 x both / (2 x own + 2 x 1600 square codes): grain bends at random, and that pulls it to 1 where there is
    // little else. 4 x (1600 / 64 + 1.5) and the half below: half of the last digit for each of the three. What is over 1 the packing cuts off.
    const __m128i none = _mm_set1_epi16(106), one = _mm_set1_epi16(1), half = _mm_set1_epi16(-32768), zero = _mm_setzero_si128();
    for (int x = -3; x < w + 3; x += 8) {
        auto three = [&](const short *v) { return _mm_adds_epi16(_mm_adds_epi16(load8(v + x - 2), load8(v + x)), load8(v + x + 2)); };
        const __m128i n = add(_mm_slli_epi16(three(own), 2), none), c = add(three(both), one);
        auto slope = [](__m128i c, __m128i n) { return _mm_cvtps_epi32(_mm_div_ps(_mm_cvtepi32_ps(c), _mm_cvtepi32_ps(n))); };
        const __m128i k = _mm_packs_epi32(slope(_mm_unpacklo_epi16(half, c), _mm_unpacklo_epi16(n, zero)), slope(_mm_unpackhi_epi16(half, c), _mm_unpackhi_epi16(n, zero)));
        const __m128i m = load8(p[3] + x), v = _mm_sub_epi16(add(m, m), add(load8(p[2] + x), load8(p[4] + x))), o = load8(bend + x);
        _mm_storeu_si128((__m128i *)(out + x), _mm_sub_epi16(_mm_sub_epi16(add(v, v), o), _mm_mulhi_epi16(add(o, o), k)));
    }
}

// At 320 x 240 the sensor makes each pixel of four of its own, alike in colour and two apart: columns 4i and 4i + 2 for the even
// pixels, but 4i + 3 and 4i + 5 for the odd ones; rows 4j and 4j + 2, and 4j + 1 and 4j + 3. So the colours lie 3, 1, 3, 1 of its columns
// apart and 1, 3, 1, 3 rows, not evenly, and edges would get coloured rims. Each pixel is worked out an eighth of the way to the next one
// of its colour, by a cubic through four of them: then they lie evenly. (Measured 28 December by the dark pattern of both sizes, in every
// mode of both cameras; against a still scene at 640 x 480 a quarter less error at edges. The groups can't be moved.)
void Processor::place(int ready) {
    const int w = w_, h = h_;
    const __m128i sign = _mm_set1_epi16((short)0x8000), k0 = _mm_set1_epi32((-37 << 16) | (-49 & 0xFFFF)), k1 = _mm_set1_epi32((int)((uint32_t)-7 << 16 | 93));
    auto toward = [&](__m128i away, __m128i own, __m128i next, __m128i after) {  // -49, 987, 93, -7 of 1024
        away = _mm_xor_si128(away, sign), own = _mm_xor_si128(own, sign), next = _mm_xor_si128(next, sign), after = _mm_xor_si128(after, sign);
        const __m128i lo = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(away, own), k0), _mm_madd_epi16(_mm_unpacklo_epi16(next, after), k1));
        const __m128i hi = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(away, own), k0), _mm_madd_epi16(_mm_unpackhi_epi16(next, after), k1)), half = _mm_set1_epi32(512);
        return _mm_xor_si128(_mm_adds_epi16(own, _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(lo, half), 10), _mm_srai_epi32(_mm_add_epi32(hi, half), 10))), sign);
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

void Processor::toGreen(int y) {
    const int w = w_, h = h_, P = 16, W = w + 2 * P;
    auto mirror = [h](int r) { return r < 0 ? -r : r >= h ? 2 * (h - 1) - r : r; };  // keeps the Bayer pattern
    for (; padded_ <= (std::min)(y + 4, h - 1); padded_++) {
        const uint16_t *s = mosaic() + (size_t)padded_ * w;
        short *q = &bayer_[(size_t)(padded_ & 7) * W + P];
        for (int x = 0; x < w; x += 8) _mm_storeu_si128((__m128i *)(q + x), _mm_srli_epi16(_mm_adds_epu16(load8(s + x), _mm_set1_epi16(16)), 5));
        for (int k = 1; k <= P; k++) q[-k] = q[k], q[w - 1 + k] = q[w - 1 - k];
    }
    // work_: along the row; along the columns in the last 4 rows; how much each changes there, over 3 pixels, in the last 2 rows
    short *along = &work_[P], *changes = along + 5 * W;
    auto down = [&](int r) { return along + (size_t)(1 + (mirror(r) & 3)) * W; };
    const short *p[7];
    for (int i = 0; i < 7; i++) p[i] = &bayer_[(size_t)(y & 7) * W + P + i - 3];
    bent(p, w, along, bends_.data());
    for (int r = y ? y + 1 : 0; r <= (std::min)(y + 1, h - 1); r++) {
        for (int i = 0; i < 7; i++) p[i] = &bayer_[(size_t)(mirror(r + i - 3) & 7) * W + P];
        bent(p, w, down(r), bends_.data());
    }
    const short *above = down(y - 1), *here = down(y), *below = down(y + 1);
    short *was[2], *now[2];
    for (int k = 0; k < 2; k++) {
        now[k] = changes + (size_t)(2 * k + (y & 1)) * W, was[k] = y ? changes + (size_t)(2 * k + (~y & 1)) * W : now[k];
        alignas(16) short one[640 + 32];
        for (int x = -1; x < w + 1; x += 8) {
            const __m128i a = load8(k ? above + x : along + x - 1), b = load8(k ? below + x : along + x + 1);
            _mm_storeu_si128((__m128i *)(one + 8 + x), _mm_srai_epi16(_mm_max_epi16(_mm_subs_epi16(a, b), _mm_subs_epi16(b, a)), 2));
        }
        for (int x = 0; x < w; x += 8) _mm_storeu_si128((__m128i *)(now[k] + x), _mm_add_epi16(_mm_add_epi16(load8(one + 7 + x), load8(one + 9 + x)), load8(one + 8 + x)));
    }
    y & 1 ? mix<0>(y, now, was, along, above, here, below) : mix<1>(y, now, was, along, above, here, below);
}

// The rest of toGreen(): the two guesses weighted, for the row's coloured pixels, which are its even (0) or odd ones (1).
template <int colour>
void Processor::mix(int y, const short *const now[2], const short *const was[2], const short *along, const short *above, const short *here, const short *below) {
    const int w = w_;
    const int n = w / 2;
    const uint16_t *raw = mosaic() + (size_t)y * w;
    short *g = &own_g_[(size_t)(y & 7) * (n + 16) + 1], *d = &own_d_[(size_t)(y & 7) * (n + 16) + 1];
    const __m128 four = _mm_set1_ps(4), part = _mm_set1_ps(0.125f);
    for (int k = 0; k < n; k += 8) {
        __m128i green[2], own[2];
        for (int i = 0; i < 2; i++) {
            const int x = 2 * k + 8 * i;
            auto each2 = [&](__m128i v) { return _mm_srai_epi32(colour ? v : _mm_slli_epi32(v, 16), 16); };
            auto less = [&](const short *a, const short *b, const short *c) {  // green less colour, times 128
                const __m128i m = load8(b + x);
                return _mm_cvtepi32_ps(each2(_mm_subs_epi16(_mm_subs_epi16(_mm_adds_epi16(load8(a + x), load8(c + x)), m), m)));
            };
            auto change = [&](int i) {
                const __m128 v = _mm_cvtepi32_ps(each2(_mm_adds_epi16(load8(now[i] + x), load8(was[i] + x))));
                return _mm_add_ps(_mm_mul_ps(v, v), four);
            };
            const __m128 a = change(1), b = change(0), v = _mm_add_ps(_mm_mul_ps(a, less(along - 1, along, along + 1)), _mm_mul_ps(b, less(above, here, below)));
            const __m128i c = load8(raw + x);
            own[i] = _mm_srli_epi32(_mm_add_epi32(colour ? _mm_srli_epi32(c, 16) : _mm_srli_epi32(_mm_slli_epi32(c, 16), 16), _mm_set1_epi32(8)), 4);
            green[i] = _mm_add_epi32(own[i], _mm_cvtps_epi32(_mm_mul_ps(_mm_div_ps(v, _mm_add_ps(a, b)), part)));
        }
        const __m128i v = _mm_min_epi16(_mm_max_epi16(_mm_packs_epi32(green[0], green[1]), _mm_setzero_si128()), _mm_set1_epi16(4080));
        _mm_storeu_si128((__m128i *)(g + k), v), _mm_storeu_si128((__m128i *)(d + k), _mm_sub_epi16(_mm_packs_epi32(own[0], own[1]), v));
    }
    g[-1] = g[0], g[n] = g[n - 1], d[-1] = d[0], d[n] = d[n - 1];
}

// How much this row's colour, red or blue, changes for each step its green changes, from the bends of both (their Laplacians) in the
// 3 x 2 cells around. Where green and red change alike that is 1, as the sharp demosaic took for granted everywhere; at the edge of a
// coloured thing it is not, and there the difference to green jumps and gave false colours. From "minimized-Laplacian residual
// interpolation" (Kiku, Monno, Tanaka and Okutomi 2014), made cheap: compare.py has both. Needs the greens of row y + 2.
void Processor::slopes(int y) {
    const int n = w_ / 2, which = y & 1;
    auto row = [&](const std::vector<short> &v, int r) { return &v[(size_t)((r < 0 ? -r : r >= h_ ? 2 * (h_ - 1) - r : r) & 7) * (n + 16) + 1]; };
    int *both = products_[which].data() + 1, *green = both + n + 16;
    alignas(16) int now[2][320 + 16];
    const short *d[3], *g[3];
    for (int i = 0; i < 3; i++) d[i] = row(own_d_, y + 2 * i - 2), g[i] = row(own_g_, y + 2 * i - 2);
    auto bend = [](const short *const *v, int x) {
        const __m128i m = load8(v[1] + x);
        return _mm_sub_epi16(_mm_slli_epi16(m, 2), _mm_add_epi16(_mm_add_epi16(load8(v[0] + x), load8(v[2] + x)), _mm_add_epi16(load8(v[1] + x - 1), load8(v[1] + x + 1))));
    };
    for (int x = 0; x < n; x += 8) {
        const __m128i b = bend(g, x), a = _mm_srai_epi16(bend(d, x), 1);  // half, so that six fit
        for (int k = 0; k < 2; k++) {
            const __m128i m = k ? b : a, lo = _mm_mullo_epi16(m, b), hi = _mm_mulhi_epi16(m, b);
            _mm_store_si128((__m128i *)(now[k] + 4 + x), _mm_unpacklo_epi16(lo, hi)), _mm_store_si128((__m128i *)(now[k] + 8 + x), _mm_unpackhi_epi16(lo, hi));
        }
    }
    for (auto &v : now) v[3] = v[4], v[n + 4] = v[n + 3];
    if (y < 2) std::fill(both - 1, both + n + 1, 0), std::fill(green - 1, green + n + 1, 0);  // no row above
    short *to = slope_[which].data();
    // Grain bends both at random. 400 square codes of nothing pull the slope to 1 where there is little else. Over 1 more or less the packing cuts off.
    const __m128 none = _mm_set1_ps(400 * 256), q16 = _mm_set1_ps(65536);
    for (int x = 0; x < n; x += 8) {
        __m128i s[2];
        for (int i = 0; i < 2; i++) {
            auto sum = [&](int k, int *before) {
                const int *v = now[k] + 4 + x + 4 * i;
                const __m128i t = _mm_add_epi32(_mm_add_epi32(load8(v - 1), load8(v + 1)), load8(v)), all = _mm_add_epi32(t, load8(before + x + 4 * i));
                _mm_storeu_si128((__m128i *)(before + x + 4 * i), t);
                return _mm_cvtepi32_ps(all);
            };
            s[i] = _mm_cvtps_epi32(_mm_div_ps(_mm_mul_ps(sum(0, both), q16), _mm_add_ps(sum(1, green), none)));
        }
        _mm_storeu_si128((__m128i *)(to + x), _mm_packs_epi32(s[0], s[1]));
    }
}

// Second half: the row's green, and red and blue, which follow the green by slopes() instead of one to one: the colour of the pixels around
// + slope x (the green here - the green there). raw: the row itself; g, d: the green and the colour less green of the cells above, in the row
// and below; own, other: slopes less 1 of the row's own colour and of the other one.
static void colours(const uint16_t *raw, const short *const g[3], const short *const d[3], const short *own, const short *other, int odd, int w, Row &o) {
    uint16_t *mine = odd ? o.b : o.r, *theirs = odd ? o.r : o.b;
    const int left = odd ? 0 : -1, side = odd ? -1 : 1;  // the cell with the own colour before a green pixel; the one beside a coloured pixel
    auto add = [](__m128i a, __m128i b) { return _mm_add_epi16(a, b); };
    auto part = [](__m128i v, __m128i slope) { return _mm_add_epi16(_mm_slli_epi16(_mm_mulhi_epi16(v, slope), 1), _mm_srli_epi16(_mm_mullo_epi16(v, slope), 15)); };  // v x slope, Q15
    auto put = [&](uint16_t *to, __m128i green, __m128i coloured) {  // on the green pixels and the others, four times their value
        auto end = [](__m128i v) { return _mm_srli_epi16(_mm_add_epi16(_mm_min_epi16(_mm_max_epi16(v, _mm_setzero_si128()), _mm_set1_epi16(4 * 4080)), _mm_set1_epi16(2)), 2); };
        green = end(green), coloured = end(coloured);
        const __m128i a = odd ? coloured : green, b = odd ? green : coloured;
        _mm_storeu_si128((__m128i *)to, _mm_unpacklo_epi16(a, b)), _mm_storeu_si128((__m128i *)(to + 8), _mm_unpackhi_epi16(a, b));
    };
    for (int k = 0; k < w / 2; k += 8) {
        auto each2 = [&](__m128i v) { return _mm_srli_epi32(_mm_add_epi32(odd ? _mm_srli_epi32(v, 16) : _mm_srli_epi32(_mm_slli_epi32(v, 16), 16), _mm_set1_epi32(8)), 4); };
        const __m128i here = _mm_slli_epi16(_mm_packs_epi32(each2(load8(raw + 2 * k)), each2(load8(raw + 2 * k + 8))), 2), at = load8(g[1] + k), at4 = _mm_slli_epi16(at, 2);  // green
        auto beside = [&](const short *v) { const __m128i s = add(load8(v + k + left), load8(v + k + left + 1)); return add(s, s); };
        auto updown = [&](const short *const *v, int k) { return add(load8(v[0] + k), load8(v[2] + k)); };
        const __m128i a = load8(own + k), b = load8(other + k), dv = updown(d, k), gv = updown(g, k);
        auto follow = [&](__m128i green, __m128i less, __m128i there, __m128i slope) { return _mm_adds_epi16(add(green, less), part(_mm_sub_epi16(green, there), slope)); };
        put(mine + 2 * k, follow(here, beside(d[1]), beside(g[1]), a), _mm_slli_epi16(add(at, load8(d[1] + k)), 2));
        put(o.g + 2 * k, here, at4);
        put(theirs + 2 * k, follow(here, add(dv, dv), add(gv, gv), b), follow(at4, add(dv, updown(d, k + side)), add(gv, updown(g, k + side)), b));
    }
}

// Demosaics one GRBG row after the brightness/contrast/gamma table and the saturation/hue matrix; out: w numbers of blue, of green
// and of red. Rows and columns past the edge mirror, which keeps the pattern.
void Processor::line(int y, uint16_t *out) {
    const Tables &t = t_;
    const int w = w_, h = h_;
    Row row;
    if (t.sharp) {
        for (; greened_ < (std::min)(h, y + 3); greened_++) toGreen(greened_);
        if (!y) std::fill(slope_[1].begin(), slope_[1].end(), (short)0);
        slopes(y);
        const short *g[3], *d[3];
        for (int i = 0; i < 3; i++) {
            const int r = y + i - 1;
            const size_t at = (size_t)((r < 0 ? 1 : r >= h ? h - 2 : r) & 7) * (w / 2 + 16) + 1;
            g[i] = &own_g_[at], d[i] = &own_d_[at];
        }
        colours(mosaic() + (size_t)y * w, g, d, slope_[y & 1].data(), slope_[~y & 1].data(), y & 1, w, row);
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
    (t.colour == 0 ? finish<0> : t.colour == 1 ? finish<1> : finish<2>)(row, w, t.plain ? nullptr : t.autoLevels ? &levelled_ : &t.lut, t.rgb, out);
    if (t.mirror) for (int c = 0; c < 3; c++) std::reverse(out + c * w, out + (c + 1) * w);
}

void Processor::begin(Format f, uint8_t *out, bool bottomUp, uint64_t id) {
    bool fresh;
    {
        std::lock_guard<std::mutex> lk(lock_);
        t_ = wanted_;
        fresh = fresh_ || denoised_ < 0;  // the frame to start from was dropped halfway
        fresh_ = false;
        early_ = w_ == 640 && wantFps_ > 100, mendedRows_ = 0;
        if (wantPeriod_ != lightPeriod_ || wantLines_ != frameLines_) {  // new mode or setting: start over
            lightPeriod_ = wantPeriod_, frameLines_ = wantLines_;
            lastId_[0] = lastId_[1] = 0, exposure_[0] = exposure_[1] = 0;
        }
    }
    banding_ = lightPeriod_ > 0 && w_ > 0;
    debanded_ = 0, bandDone_ = false;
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
    steadied_ = denoised_ = widened_ = shaded_ = nextPair_ = coloured_ = cells_ = greened_ = padded_ = lined_ = acrossed_ = placedRows_ = 0;
    if (t_.shading && (changed || gainStrength_ != t_.shadingStrength || gain_.size() != (size_t)w_ * h_)) buildGain();
    if (filtered_.size() != (size_t)w_ * h_ + 16) filtered_.assign((size_t)w_ * h_ + 16, 0);  // 16: see demosaicRowSharp
    if (w_ == 320) placed_.resize((size_t)w_ * h_ * 2);
    frame_++;
    if (!t_.denoise) return;
    if (state_.size() != (size_t)w_ * h_) {
        steady_.assign((size_t)w_ * h_, 0);
        state_.assign((size_t)w_ * h_, 0), age_.assign((size_t)w_ * h_, 8), drift_.assign((size_t)w_ * h_, 0), off_.assign((size_t)(w_ + 8) * 8, 0);
        fresh = true;
    }
    if (fresh) {
        denoised_ = -1;  // rows() starts the running average from the first frame
        for (auto &row : noise_) for (auto &col : row) std::fill(col, col + 8, 4.0f);
    }
    // How many frames to average, for each brightness: in automatic as many as it takes until the noise left in the finished
    // picture is `calm` codes. An average of n frames leaves 1/sqrt(2n - 1) of the noise, which is what was found in the last
    // frame times what the lift and the levels make of it: so the dark parts, and every part in little light, get more frames than bright ones.
    const double calm = 0.25;  // less than 8 bits can show (0.29)
    for (int b = 0; b < 8; b++) {
        const double steep = (liftLut_[(b * 32 + 24) * 16] - liftLut_[(b * 32 + 8) * 16]) / 4096.0 * 255 / (whiteAt_ - blackAt_);
        for (int c = 0; c < 4; c++) {
            const double left = kSigma * noise_[c >> 1][c & 1][b] * steep / calm;
            most_[c >> 1][c & 1][b] = t_.adapts ? (float)(std::min)((std::max)((left * left + 1) / 2, 2.0), (double)kMostFrames) : (float)(2 * pow(kMostFrames / 2.0, t_.strength / 100.0));
        }
    }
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
        for (int c = 0; c < 4; c++) pooled_[c >> 1][c & 1][b] = noise_[c >> 1][c & 1][b] / mix / 80 * 1.3f;  // 25 pixels have a fifth of one's noise; 1.3: tuned (eyetest ghost)
    }
    for (int i = 0; i <= kMostFrames * 8; i++) ageScale_[i] = sqrtf(1 / (1 + 8.0f / (std::max)(i, 8)));
    cell_.resize((size_t)80 * (w_ / 2 + 20));
    // The noise the filter leaves, a share of what it found; between two brightness steps, between their levels.
    const double part = t_.strength / 50.0;
    for (int i = 0; i < 256; i++) {
        const double at = (std::min)((std::max)((from_[i] - 16) / 32.0, 0.0), 7.0), steep = steeper_[i];
        const int b = (std::min)((int)at, 6);
        auto level = [&](int r, int c) { return steep * (noise_[r][c][b] + (noise_[r][c][b + 1] - noise_[r][c][b]) * (at - b)); };
        alikeG_[i] = (short)(2 + part * (std::max)(level(0, 0), level(1, 1)));
        alikeC_[0][i] = (short)(std::min)(4080.0, 8 * (2 + 4 * part * level(0, 1))), alikeC_[1][i] = (short)(std::min)(4080.0, 8 * (2 + 4 * part * level(1, 0)));
    }
    memset(hist_, 0, sizeof hist_);
}

bool Processor::rows(const uint8_t *bayer, int ready) {
    const int h = h_;
    if (ready > h) ready = h;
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
        if (ready == h && nextPair_ < h && !bandDone_) {
            for (double &v : strips_) v /= 64.0 * (w_ / LampLight::X) * (h_ / LampLight::S) / 2;
            lamps_[turn_ == Camera::kShort].frame(strips_.data()), bandDone_ = true, lastId_[turn_ == Camera::kShort] = id_;
        }
        bayer = clean_.data();
    }
    if (turn_) {
        ready &= ~1;
        if (ready > merged_) merge(bayer, merged_, ready), merged_ = ready;
        if (merged_ == h) seen_[turn_ == Camera::kShort].whole = true;
        if (merged_ == h && turn_ == Camera::kShort && cellsSeen_) {
            int i = 71;
            for (int n = 0; i > 0 && (n += above_[i]) * 2000 <= cellsSeen_;) i--;  // a small lamp may burn out
            brightest_ = (std::min)(1 + i / 10.0f, 8.0f), cellsSeen_ = 0;
            if (tinted_ > 100) for (int c = 1; c < 3; c++) tint_[c] += 0.1f * ((float)(std::min)((std::max)(tints_[c] / (std::max)(tints_[0], 1.0), 0.25), 4.0) - tint_[c]);
        }
        if (merged_ == h && nextPair_ < h && !logs_.empty()) findBase(), logs_.clear();
        if (merged_ == h && turn_ == Camera::kShort && pairs_ && !blackKnown_ && darks_ <= 500) blackKnown_ = 1;  // nothing dark to learn from, or to spoil
        if (merged_ == h && darks_ > 500) {
            const float part = turn_ == Camera::kShort ? 1.0f / (std::min)(++blackKnown_, 10) : 0.1f;
            for (int r = 0; r < 2; r++) for (int c = 0; c < 2; c++) black_[r][c] = (std::min)((std::max)(black_[r][c] + part * darker_[r][c] / darks_, -2048.0f), 2048.0f);  // blue at 100 fps: 1200 (30 December)
            darks_ = 0;
        }
        bayer = both_.data();
    }
    if (t_.denoise) {
        if (denoised_ < 0) {  // first frame: the average starts here, so it passes unchanged
            if (ready < h) return false;
            for (size_t i = 0; i < state_.size(); i++) state_[i] = (uint16_t)(bayer[i] << 8);
            denoised_ = 0;
        }
        const int upTo = ready == h ? h : ready - 2;  // a row needs the two below it
        steadyRows(bayer, ready);
        if (upTo > denoised_) denoise(steady_.data(), denoised_, upTo), denoised_ = upTo;
        colour(denoised_);
        ready = coloured_;
    } else {
        widen(bayer, widened_, ready);
        widened_ = ready;
    }
    if (t_.shading) {  // after the noise filter, so its noise level is measured unscaled
        if (ready > shaded_) shade(shaded_, ready);
        shaded_ = ready;
    }
    if (w_ == 320) place(ready), ready = placedRows_;
    // A source row pair needs one row below it too, five for the sharp demosaic and more for LumaSharpen (except at the bottom).
    while (nextPair_ < h && (nextPair_ + (t_.sharp ? 7 : 2) + t_.sharpen < ready || ready == h)) {
        pair(nextPair_);
        nextPair_ += 2;
    }
    if (nextPair_ >= h) findLevels();
    return nextPair_ >= h;
}

// LumaSharpen, by CeeJay.dk (SweetFX, MIT licence): what a pixel's brightness differs from its blurred surroundings is added to it, up to
// a limit. The very sums his shader makes, which reads between the pixels to get several with one look (eyetest compares them).
// On the processor: a graphics card needs 1 to 2.5 ms to get the picture, and give it back, in which this has long been done.
void Processor::sharpen(int y, uint16_t *out) const {
    const int w = w_;
    const Tables &t = t_;
    const uint16_t *in = &lines_[(size_t)w * 3 * (2 + (y & 7))], *l[5];
    for (int i = -2; i <= 2; i++) l[i + 2] = &lumas_[(size_t)((std::min)((std::max)(y + i, 0), h_ - 1) & 7) * (w + 16) + 8];
    const __m128i most = _mm_set1_epi16((short)(std::min)(t.most, 32767)), least = _mm_sub_epi16(_mm_setzero_si128(), most);
    for (int x = 0; x < w; x += 8) {
        const __m128i c = load8(l[2] + x);
        auto to = [&](int dx, int dy) { return _mm_sub_epi16(c, load8(l[2 + dy] + x + dx)); };
        auto four = [&](int dx, int dy) { return _mm_add_epi16(_mm_add_epi16(to(dx, dy), to(-dx, -dy)), _mm_add_epi16(to(dy, -dx), to(-dy, dx))); };  // turned by 90 degrees; at most 32764
        __m128i lo = _mm_set1_epi32(4096), hi = lo;
        auto add = [&](__m128i v, short k) {
            const __m128i a = _mm_mullo_epi16(v, _mm_set1_epi16(k)), b = _mm_mulhi_epi16(v, _mm_set1_epi16(k));
            lo = _mm_add_epi32(lo, _mm_unpacklo_epi16(a, b)), hi = _mm_add_epi32(hi, _mm_unpackhi_epi16(a, b));
        };
        add(four(1, 0), t.tap[0]), add(four(1, 1), t.tap[1]);
        if (t.sharpen == 2) add(four(2, 0), t.tap[2]), add(four(2, 1), t.tap[3]);
        __m128i s = _mm_min_epi16(_mm_max_epi16(_mm_packs_epi32(_mm_srai_epi32(lo, 13), _mm_srai_epi32(hi, 13)), least), most);
        if (onlySharpening) s = _mm_adds_epi16(s, s), s = _mm_adds_epi16(s, s);
        const __m128i more = _mm_max_epi16(s, _mm_setzero_si128()), less = _mm_sub_epi16(more, s);
        for (int k = 0; k < 3; k++) {
            const __m128i v = _mm_subs_epu16(_mm_adds_epu16(onlySharpening ? _mm_set1_epi16(32640) : load8(in + k * w + x), more), less);
            _mm_storeu_si128((__m128i *)(out + k * w + x), _mm_sub_epi16(_mm_adds_epu16(v, _mm_set1_epi16(255)), _mm_set1_epi16(255)));  // at most code 255, so that the dither has room
        }
    }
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
        sharpen(sy, t.flip ? l1 : l0), sharpen(sy + 1, t.flip ? l0 : l1);
    }
    const int oy = t.flip ? h - 2 - sy : sy;  // l0 is output row oy, l1 is oy + 1
    if (oy < cut_ || oy >= h - cut_) return;
    const int rows = h - 2 * cut_, to = oy - cut_;  // written: how many, and where these two go
    uint8_t *out = out_;
    // The last step, from 1/256 codes to whole ones, with blue noise: a tone between two codes becomes a mix of both, so steepened tones
    // leave no gaps; a whole code stays that code. Green has it upside down, which halves the change in brightness. CeeJay judged it
    // by eye (tools/dither) best of seven, his own lattice next; on a CPU it costs no more than that one.
    const __m128i zero = _mm_setzero_si128(), all = _mm_set1_epi8(-1);
    auto bytes = [&](const uint16_t *l, __m128i d) {  // 16 of them
        return _mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(load8(l), _mm_unpacklo_epi8(d, zero)), 8), _mm_srli_epi16(_mm_add_epi16(load8(l + 8), _mm_unpackhi_epi8(d, zero)), 8));
    };
    if (f_ == Format::RGB24) {
        for (int k = 0; k < 2; k++) {
            const int row = oy + k;
            const uint16_t *l = k ? l1 : l0;
            uint8_t *o = out + (size_t)(bottomUp_ ? rows - 1 - to - k : to + k) * w * 3;
            for (int x = 0; x < w; x += 16, o += 48) {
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
    const int *m = t.yuv;
    auto two = [](int a, int b) { return _mm_set1_epi32((a & 0xFFFF) | (int)((uint32_t)b << 16)); };
    auto half = [&](const uint16_t *l, int c, int x) { return _mm_xor_si128(load8(l + (2 - c) * w + x), kFlip); };  // colour c (red, green, blue) less 32768
    const __m128i yrg = two(m[0], m[1]), yb = two(m[2], 0), yround = _mm_set1_epi32(32768 * (m[0] + m[1] + m[2]) + 2048), from = _mm_set1_epi16(4096);
    auto Y = [&](const uint16_t *l, int x, const uint8_t *noise) {  // 16 bytes
        uint16_t v[16];
        for (int k = 0; k < 16; k += 8) {
            const __m128i r = half(l, 0, x + k), g = half(l, 1, x + k), b = half(l, 2, x + k);
            const __m128i lo = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(r, g), yrg), _mm_madd_epi16(_mm_unpacklo_epi16(b, zero), yb)), yround);
            const __m128i hi = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(r, g), yrg), _mm_madd_epi16(_mm_unpackhi_epi16(b, zero), yb)), yround);
            _mm_storeu_si128((__m128i *)(v + k), _mm_add_epi16(clampPack(_mm_srai_epi32(lo, 12), _mm_srai_epi32(hi, 12)), from));
        }
        return bytes(v, load8(noise + (x & 63)));
    };
    // u and v of 8 pairs of pixels in each of `rows` rows: eight bytes u, then eight bytes v. The factors add up to 0, so the 32768 cancel out.
    auto UV = [&](const uint16_t *l, int rows, int x, const uint8_t *noise) {
        __m128i c[2][2];
        for (int k = 0; k < 2; k++)
            for (int n = 0; n < 2; n++) {
                __m128i sum = zero;
                for (int i = 0; i < rows * 3; i++) sum = _mm_add_epi32(sum, _mm_madd_epi16(half(l + i / 3 * 3 * w, i % 3, x + 8 * n), _mm_set1_epi16((short)m[3 + k * 3 + i % 3])));
                c[k][n] = rows == 1 ? _mm_srai_epi32(_mm_add_epi32(sum, _mm_set1_epi32(4096)), 13) : _mm_srai_epi32(_mm_add_epi32(sum, _mm_set1_epi32(8192)), 14);
            }
        const __m128i d = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(noise + (x / 2 & 63))), zero);
        const __m128i u = _mm_add_epi16(_mm_xor_si128(_mm_packs_epi32(c[0][0], c[0][1]), kFlip), d), v = _mm_add_epi16(_mm_xor_si128(_mm_packs_epi32(c[1][0], c[1][1]), kFlip), _mm_sub_epi16(_mm_set1_epi16(255), d));
        return _mm_packus_epi16(_mm_srli_epi16(u, 8), _mm_srli_epi16(v, 8));
    };
    if (f_ == Format::YUY2) {
        for (int k = 0; k < 2; k++) {
            uint8_t *o = out + (size_t)(to + k) * w * 2;
            for (int x = 0; x < w; x += 16, o += 32) {
                const uint16_t *l = k ? l1 : l0;
                const uint8_t *noise = kBlueNoise[(oy + k) & 63];
                const __m128i y = Y(l, x, noise), c = UV(l, 1, x, noise), uv = _mm_unpacklo_epi8(c, _mm_srli_si128(c, 8));
                _mm_storeu_si128((__m128i *)o, _mm_unpacklo_epi8(y, uv)), _mm_storeu_si128((__m128i *)(o + 16), _mm_unpackhi_epi8(y, uv));
            }
        }
    } else {  // I420: Y plane, then U and V at half size
        uint8_t *y0 = out + (size_t)to * w, *up = out + (size_t)w * rows + (size_t)(to / 2) * (w / 2), *vp = up + (size_t)(w / 2) * (rows / 2);
        for (int x = 0; x < w; x += 16) {
            _mm_storeu_si128((__m128i *)(y0 + x), Y(l0, x, kBlueNoise[oy & 63])), _mm_storeu_si128((__m128i *)(y0 + w + x), Y(l1, x, kBlueNoise[(oy + 1) & 63]));
            const __m128i c = UV(l0, 2, x, kBlueNoise[(oy / 2 + 32) & 63]);  // l1 follows l0
            _mm_storel_epi64((__m128i *)(up + x / 2), c), _mm_storel_epi64((__m128i *)(vp + x / 2), _mm_srli_si128(c, 8));
        }
    }
}

} // namespace ps3eye
