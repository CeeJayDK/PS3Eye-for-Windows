// The camera's own JPEG files, taken apart as they arrive. Its bridge chip takes our raw rows for "one brightness, one colour" pairs:
// a JPEG file of half the width, 4:2:2, whose brightness is every second pixel of a row and whose two colours share those between.
// Baseline only, and only that layout; everything in the file is checked, as it comes from a device.
#pragma once
#include <emmintrin.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <utility>
#include <vector>

namespace ps3eye {

// The camera's encoder rounds towards 0, not to the nearest, and what was 0.x is 0. So each number of the file stands for a range as wide as
// its step, twice that around 0. Where in it the real one was:
// 1. First as the numbers of that frequency are spread: the smaller they usually are, the nearer to 0 (Price and Rabbani's estimate, made for
//    this way of rounding). It comes from the picture before.
// 2. Then the picture that gives is smoothed a little, each pixel towards those of its colour that are alike, and every number of the file
//    takes what the smooth picture says, as far as its range allows. So nothing is smoothed away that the file really tells.
// Nine photographs through a made-up encoder like that, without grain and with 3 codes of it: off by 3.97 and 4.18 codes as the file says it,
// 3.37 and 3.64 with the first, 3.08 and 3.25 with both, and the finished picture gains as much. It takes 1 ms a picture.
// What is beside a pixel but below its 8 rows isn't asked: 0.02 more, and no waiting.
// Still scenes of the camera itself, before 2. and with the same part for all in 1.: one picture off by 2.62, 3.18 and 5.14 codes at gain steps
// 0, 16 and 32 as the file says it, by 2.42, 3.02 and 4.15 so.
// Files with the finest tables (the camera's 0x4E at 1) say it nearly all: 2. gains nothing there and takes 1 ms, so it is left out (fine_). Still
// scenes against the mean of raw pictures: the mean of many off by 0.65 codes at gain step 0, one by 1.7 (raw 1.9); with 0x4E at 4 and both, 1.65 and 1.9.
constexpr float kCutFlat = 0.5f, kCut = 0.3f;  // the mean brightness of 8 x 8 pixels; and the others before there was a picture
constexpr int kAlike = 40 * 16;  // neighbours further off than this don't count, in 1/16 codes
constexpr int kFullFrom = 251;  // a full pixel arrives as 250 to 255. Raw pictures have next to none from 250 to 254, and highlights are told by 255

class JpegIn {
public:
    // A new picture of w x h raw pixels, w a multiple of 32 and h of 8.
    void begin(int w, int h) {
        for (int t = 0; t < 2; t++) for (int k = 1; seen_ && k < 64; k++) {  // twice as many blocks as units
            const float each = 2.0f * seen_ / (std::max)((float)sum_[t][k], 0.5f);
            cut_[t][k] = 1 / log1pf(each) - 1 / each;
        }
        memset(sum_, 0, sizeof sum_), seen_ = 0;
        w_ = w, h_ = h, data_.clear(), at_ = 0, head_ = bad_ = false, row_ = col_ = 0, bits_ = 0, have_ = 0, dc_[0] = dc_[1] = dc_[2] = 0;
        values_.resize((size_t)w * 8), rows_.resize((size_t)2 * kRows * (w / 2 + 16)), floats_.resize((size_t)w * 8 + 4);
    }
    JpegIn() { for (auto &t : cut_) for (float &c : t) c = kCut; }
    // More of the file. Returns the rows finished so far in out (w bytes a row), or -1 once it makes no sense.
    int feed(const uint8_t *p, size_t n, uint8_t *out) {
        if (bad_ || (bad_ = data_.size() + n > (size_t)w_ * h_ * 2)) return -1;  // none is that big
        data_.insert(data_.end(), p, p + n);
        if (!head_ && !header()) return bad_ ? -1 : 0;
        while (row_ < h_ / 8) {
            const State was = {at_, bits_, have_, {dc_[0], dc_[1], dc_[2]}};
            const int r = unit(&values_[(size_t)col_ * 256]);
            if (r < 0) { bad_ = true; return -1; }
            if (!r) { at_ = was.at, bits_ = was.bits, have_ = was.have, memcpy(dc_, was.dc, sizeof dc_); break; }  // the rest of it is still to come
            if (++col_ == w_ / 32) pixels(out + (size_t)row_ * 8 * w_), col_ = 0, row_++;
        }
        return row_ * 8;
    }
    // The steps of the camera's encoder, by table (brightness, colour) and frequency, for a transform that keeps the size. False: none yet, or so fine that
    // nothing is lost.
    bool steps(float out[2][64]) const {
        for (int k = 0; k < 64; k++) out[0][k] = q_[0][k] * 8 / scale(k), out[1][k] = q_[1][k] * 8 / scale(k);
        return !tables_.empty() && !fine_;
    }
    size_t bytes() const { return data_.size(); }

private:
    struct State { size_t at; uint64_t bits; int have; int dc[3]; };
    struct Huff { uint16_t fast[512]; int32_t limit[18]; int32_t from[17]; uint8_t sym[256]; bool ok = false; int32_t both[2048]; };  // fast: length << 8 | symbol, 0: longer. both: code and number in 11 bits, number << 16 | zeros before it << 8 | length
    int w_ = 0, h_ = 0, row_ = 0, col_ = 0, have_ = 0, dc_[3] = {};
    size_t at_ = 0;
    uint64_t bits_ = 0;
    bool head_ = false, bad_ = false, fine_ = false;
    std::vector<uint8_t> data_;
    static constexpr int kRows = 10;  // the 8 that are made, after the last two of those above
    std::vector<int16_t> values_;     // of a row of units, block by block
    std::vector<int16_t> rows_;       // its pixels less 128, in 1/16 codes: the bright ones, then the colours
    std::vector<float> floats_;
    float cut_[2][64];                // what was cut off, by table and frequency
    int sum_[2][64] = {}, seen_ = 0;  // the sizes of the numbers so far; units
    std::vector<uint8_t> tables_;  // the file's head as it was when the tables below were made: always the same one
    float q_[2][64] = {};
    Huff huff_[2][2];

    static const uint8_t *zigzag() {
        static const uint8_t z[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                                      35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
        return z;
    }

    static float scale(int k) {  // the inverse transform's own
        static const double s[8] = {1, 1.387039845, 1.306562965, 1.175875602, 1, 0.785694958, 0.541196100, 0.275899379};
        return (float)(s[k >> 3] * s[k & 7]);
    }

    bool header() {  // false: not all here yet, or bad_
        const uint8_t *d = data_.data();
        const size_t n = data_.size();
        size_t i = 2;
        for (;; ) {  // is it all here?
            if (n < i + 4) return false;
            const size_t len = d[i + 2] << 8 | d[i + 3];
            if (d[0] != 0xff || d[1] != 0xd8 || d[i] != 0xff || len < 2 || i > 4096) return !(bad_ = true);
            if (n < i + 2 + len) return false;
            const bool last = d[i + 1] == 0xda;
            i += 2 + len;
            if (last) break;
        }
        at_ = i;
        if (tables_.size() != i || memcmp(tables_.data(), d, i)) {
            tables_.clear();
            if (!tables(d, i)) return !(bad_ = true);
            tables_.assign(d, d + i);
        }
        return head_ = true;
    }

    bool tables(const uint8_t *d, size_t end) {
        bool frame = false, got[2] = {};
        for (auto &a : huff_) for (Huff &h : a) h.ok = false;
        for (size_t i = 2; i < end;) {
            const int kind = d[i + 1];
            const uint8_t *p = d + i + 4, *e = d + i + 2 + (d[i + 2] << 8 | d[i + 3]);
            i = e - d;
            if (kind == 0xdb) while (p < e) {
                const int id = *p++;
                if (id > 1 || e - p < 64) return false;
                for (int k = 0; k < 64; k++) q_[id][zigzag()[k]] = (float)(p[k] * scale(zigzag()[k]) / 8);
                fine_ = p[0] == 1 && (id == 0 || fine_), got[id] = true, p += 64;
            } else if (kind == 0xc0) {
                static const uint8_t parts[] = {3, 1, 0x21, 0, 2, 0x11, 1, 3, 0x11, 1};
                if (e - p != 15 || p[0] != 8 || (p[1] << 8 | p[2]) != h_ || (p[3] << 8 | p[4]) != w_ / 2 || memcmp(p + 5, parts, sizeof parts)) return false;
                frame = true;
            } else if (kind == 0xc4) while (p < e) {
                if (e - p < 17 || (p[0] & ~0x11)) return false;
                Huff &h = huff_[p[0] >> 4][p[0] & 1];
                int n = 0, code = 0;
                memset(h.fast, 0, sizeof h.fast);
                for (int len = 1; len <= 16; len++, code <<= 1) {
                    h.from[len] = n - code;
                    if (n + p[len] > 256 || e - p < 17 + n + p[len] || code + p[len] > 1 << len) return false;
                    for (int k = 0; k < p[len]; k++, n++, code++) {
                        h.sym[n] = p[17 + n];
                        if (len <= 9) for (int f = 0; f < 1 << (9 - len); f++) h.fast[(code << (9 - len)) + f] = (uint16_t)(len << 8 | h.sym[n]);
                    }
                    h.limit[len] = code << (16 - len);
                }
                h.limit[17] = 1 << 30, h.ok = true, p += 17 + n;
                for (int i = 0; i < 2048; i++) {
                    const int len = h.fast[i >> 2] >> 8, size = h.fast[i >> 2] & 15, all = len + size;
                    h.both[i] = 0;
                    if (!len || !size || all > 11) continue;
                    int v = i >> (11 - all) & ((1 << size) - 1);
                    if (v < 1 << (size - 1)) v -= (1 << size) - 1;
                    h.both[i] = (int32_t)((uint32_t)v << 16 | (h.fast[i >> 2] >> 4 & 15) << 8 | all);
                }
            } else if (kind == 0xda) {
                static const uint8_t scan[] = {3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0};
                if (e - p != 10 || memcmp(p, scan, sizeof scan)) return false;
            } else if (kind == 0xdd || (kind > 0xc0 && kind < 0xd0)) return false;  // restarts, other kinds of JPEG
        }
        return frame && got[0] && got[1] && huff_[0][0].ok && huff_[0][1].ok && huff_[1][0].ok && huff_[1][1].ok;
    }

    bool more() {  // at least 32 bits, if there are as many
        if (have_ <= 32 && at_ + 4 <= data_.size()) {  // usually none of them is 0xff
            const uint8_t *p = &data_[at_];
            if (p[0] != 0xff && p[1] != 0xff && p[2] != 0xff && p[3] != 0xff) { bits_ = bits_ << 32 | (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3], have_ += 32, at_ += 4; return true; }
        }
        while (have_ <= 48) {
            if (at_ >= data_.size()) return false;
            const uint8_t c = data_[at_];
            if (c == 0xff) {
                if (at_ + 1 >= data_.size()) return false;
                if (data_[at_ + 1]) return false;  // the end of the picture
                at_++;
            }
            at_++, bits_ = bits_ << 8 | c, have_ += 8;
        }
        return true;
    }
    int code(const Huff &h) {  // -1: not all here, -2: no such code
        if (have_ < 16) more();
        const uint32_t next = have_ >= 16 ? (uint32_t)(bits_ >> (have_ - 16)) & 0xffff : (uint32_t)(bits_ << (16 - have_)) & 0xffff;
        int len, sym;
        if (const int f = h.fast[next >> 7]) len = f >> 8, sym = f & 255;
        else {
            for (len = 10; (int)next >= h.limit[len]; len++) ;
            if (len > 16) return have_ < 16 ? -1 : -2;
            sym = h.sym[(h.from[len] + (int)(next >> (16 - len))) & 255];
        }
        if (len > have_) return -1;
        have_ -= len;
        return sym;
    }
    bool value(int n, int &v) {
        if (have_ < n && (more(), have_ < n)) return false;
        have_ -= n;
        v = (int)(bits_ >> have_) & ((1 << n) - 1);
        if (v < 1 << (n - 1)) v -= (1 << n) - 1;
        return true;
    }
    int block(int part, int16_t *c) {  // 1: done, 0: not all here, -1: nonsense
        const int t = part > 0;
        int s = code(huff_[0][t]), v = 0;
        if (s < 0) return s + 1;
        if (s > 11) return -1;
        if (s && !value(s, v)) return 0;
        memset(c, 0, 64 * sizeof *c);
        dc_[part] += v;
        if (dc_[part] < -4096 || dc_[part] > 4096) return -1;
        c[0] = (int16_t)dc_[part];
        const Huff &ac = huff_[1][t];
        const uint8_t *const at = zigzag();
        for (int k = 1; k < 64;) {
            if (have_ < 32) more();
            const uint64_t bits = bits_;
            int have = have_;
            for (int b; k < 64 && have >= 11 && (b = ac.both[bits >> (have - 11) & 2047]) != 0; k++) {  // short ones, as most are
                if ((k += b >> 8 & 255) > 63) return -1;
                have -= b & 255, c[at[k]] = (int16_t)(b >> 16);
            }
            have_ = have;
            if (k > 63) break;
            const int rs = code(ac);
            if (rs < 0) return rs + 1;
            s = rs & 15, k += rs >> 4;
            if (!s && rs != 0xf0) { if (rs) return -1; break; }
            if (s) {
                if (k > 63) return -1;
                if (!value(s, v)) return 0;
                c[at[k]] = (int16_t)v;
            }
            k++;
        }
        return 1;
    }

    static void pass(__m128 *v) {  // Arai, Agui and Nakajima's, four columns at once
        const __m128 two = _mm_set1_ps(1.414213562f);
        __m128 a = _mm_add_ps(v[0], v[4]), b = _mm_sub_ps(v[0], v[4]), c = _mm_add_ps(v[2], v[6]), d = _mm_sub_ps(_mm_mul_ps(_mm_sub_ps(v[2], v[6]), two), c);
        const __m128 e0 = _mm_add_ps(a, c), e3 = _mm_sub_ps(a, c), e1 = _mm_add_ps(b, d), e2 = _mm_sub_ps(b, d);
        a = _mm_add_ps(v[5], v[3]), b = _mm_sub_ps(v[5], v[3]), c = _mm_add_ps(v[1], v[7]), d = _mm_sub_ps(v[1], v[7]);
        const __m128 o7 = _mm_add_ps(c, a), o5 = _mm_mul_ps(_mm_sub_ps(c, a), two), z = _mm_mul_ps(_mm_add_ps(b, d), _mm_set1_ps(1.847759065f));
        const __m128 o6 = _mm_sub_ps(_mm_sub_ps(z, _mm_mul_ps(b, _mm_set1_ps(2.613125930f))), o7), p5 = _mm_sub_ps(o5, o6);
        const __m128 o4 = _mm_sub_ps(_mm_sub_ps(z, _mm_mul_ps(d, _mm_set1_ps(1.082392200f))), p5);
        v[0] = _mm_add_ps(e0, o7), v[7] = _mm_sub_ps(e0, o7), v[1] = _mm_add_ps(e1, o6), v[6] = _mm_sub_ps(e1, o6);
        v[2] = _mm_add_ps(e2, p5), v[5] = _mm_sub_ps(e2, p5), v[3] = _mm_add_ps(e3, o4), v[4] = _mm_sub_ps(e3, o4);
    }
    static void forward(__m128 *v) {  // theirs the other way
        const __m128 half = _mm_set1_ps(0.707106781f);
        const __m128 s0 = _mm_add_ps(v[0], v[7]), d0 = _mm_sub_ps(v[0], v[7]), s1 = _mm_add_ps(v[1], v[6]), d1 = _mm_sub_ps(v[1], v[6]);
        const __m128 s2 = _mm_add_ps(v[2], v[5]), d2 = _mm_sub_ps(v[2], v[5]), s3 = _mm_add_ps(v[3], v[4]), d3 = _mm_sub_ps(v[3], v[4]);
        const __m128 a = _mm_add_ps(s0, s3), b = _mm_sub_ps(s0, s3), c = _mm_add_ps(s1, s2), e = _mm_mul_ps(_mm_add_ps(_mm_sub_ps(s1, s2), b), half);
        v[0] = _mm_add_ps(a, c), v[4] = _mm_sub_ps(a, c), v[2] = _mm_add_ps(b, e), v[6] = _mm_sub_ps(b, e);
        const __m128 f = _mm_add_ps(d3, d2), g = _mm_mul_ps(_mm_add_ps(d2, d1), half), i = _mm_add_ps(d1, d0), z = _mm_mul_ps(_mm_sub_ps(f, i), _mm_set1_ps(0.382683433f));
        const __m128 j = _mm_add_ps(_mm_mul_ps(f, _mm_set1_ps(0.541196100f)), z), k = _mm_add_ps(_mm_mul_ps(i, _mm_set1_ps(1.306562965f)), z), l = _mm_add_ps(d0, g), m = _mm_sub_ps(d0, g);
        v[5] = _mm_add_ps(m, j), v[3] = _mm_sub_ps(m, j), v[1] = _mm_add_ps(l, k), v[7] = _mm_sub_ps(l, k);
    }
    template <class Pass> static void both(__m128 *l, __m128 *r, Pass pass) {  // columns, then rows: l and r are the halves of 8 rows
        auto turn = [&] {
            _MM_TRANSPOSE4_PS(l[0], l[1], l[2], l[3]); _MM_TRANSPOSE4_PS(r[4], r[5], r[6], r[7]);
            _MM_TRANSPOSE4_PS(r[0], r[1], r[2], r[3]); _MM_TRANSPOSE4_PS(l[4], l[5], l[6], l[7]);
            for (int k = 0; k < 4; k++) std::swap(r[k], l[k + 4]);
        };
        pass(l), pass(r), turn(), pass(l), pass(r), turn();
    }
    static void store(const __m128 *l, const __m128 *r, int16_t *to, int step) {
        for (int y = 0; y < 8; y++) _mm_storeu_si128((__m128i *)(to + y * step), _mm_packs_epi32(_mm_cvtps_epi32(l[y]), _mm_cvtps_epi32(r[y])));
    }

    int unit(int16_t *c) {  // 32 raw pixels on 8 rows: 1, or as block
        static const int part[4] = {0, 0, 1, 2};
        for (int b = 0; b < 4; b++) if (const int r = block(part[b], c + b * 64); r <= 0) return r;
        for (int b = 0; b < 4; b++) {
            int *to = sum_[b >> 1];
            for (int k = 0; k < 64; k += 8) {
                const __m128i v = _mm_loadu_si128((const __m128i *)(c + b * 64 + k)), zero = _mm_setzero_si128(), a = _mm_max_epi16(v, _mm_sub_epi16(zero, v));
                _mm_storeu_si128((__m128i *)(to + k), _mm_add_epi32(_mm_loadu_si128((const __m128i *)(to + k)), _mm_unpacklo_epi16(a, zero)));
                _mm_storeu_si128((__m128i *)(to + k + 4), _mm_add_epi32(_mm_loadu_si128((const __m128i *)(to + k + 4)), _mm_unpackhi_epi16(a, zero)));
            }
        }
        seen_++;
        return 1;
    }

    // A row of units to 8 rows of w raw pixels.
    void pixels(uint8_t *out) {
        const int half = w_ / 2, step = half + 16, blocks = half / 8;
        int16_t *const plane[2] = {rows_.data() + 8, rows_.data() + 8 + (size_t)kRows * step};
        int16_t part8[4][64];
        const __m128 none = _mm_setzero_ps(), sign = _mm_set1_ps(-0.0f), one = _mm_set1_ps(1), to16 = _mm_set1_ps(16);
        auto value = [](const int16_t *c) { const __m128i v = _mm_loadl_epi64((const __m128i *)c); return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 16)); };
        auto weave = [&](int16_t *to, const int16_t *b, const int16_t *r) {  // the two colours, 16 pixels
            for (int y = 0; y < 8; y++, to += step) {
                const __m128i p = _mm_loadu_si128((const __m128i *)(b + y * 8)), q = _mm_loadu_si128((const __m128i *)(r + y * 8));
                _mm_storeu_si128((__m128i *)to, _mm_unpacklo_epi16(p, q)), _mm_storeu_si128((__m128i *)(to + 8), _mm_unpackhi_epi16(p, q));
            }
        };
        for (int u = 0; u < blocks / 2; u++) {
            for (int b = 0; b < 4; b++) {
                const int16_t *c = &values_[(size_t)u * 256 + b * 64];
                const int t = b >> 1;
                __m128 l[16];
                for (int k = 0; k < 16; k++) {
                    const __m128 v = value(c + k * 4), s = _mm_and_ps(v, sign), some = _mm_cmpneq_ps(v, none);
                    l[(k >> 1) + (k & 1) * 8] = _mm_mul_ps(_mm_mul_ps(_mm_add_ps(v, _mm_and_ps(some, _mm_or_ps(s, _mm_loadu_ps(cut_[t] + k * 4)))), _mm_loadu_ps(q_[t] + k * 4)), to16);
                }
                both(l, l + 8, pass);
                if (b < 2) store(l, l + 8, plane[0] + 2 * step + u * 16 + b * 8, step);
                else store(l, l + 8, part8[b], 8);
            }
            weave(plane[1] + 2 * step + u * 16, part8[2], part8[3]);
        }
        for (int16_t *p : plane) {
            if (!row_) memcpy(p, p + 4 * step, half * 2), memcpy(p + step, p + 3 * step, half * 2);  // the two above mirror those below
            for (int y = 0; y < kRows; y++) p[y * step - 1] = p[y * step + 1], p[y * step + half] = p[y * step + half - 2];
        }
        const __m128i mid = _mm_set1_epi16(128 * 16 + 8), full = _mm_set1_epi8((char)kFullFrom);
        auto bytes = [&](const int16_t *a, const int16_t *b) {
            auto get = [&](const int16_t *p) { return _mm_srai_epi16(_mm_adds_epi16(_mm_loadu_si128((const __m128i *)p), mid), 4); };
            const __m128i v = _mm_packus_epi16(get(a), get(b));
            return _mm_or_si128(v, _mm_cmpeq_epi8(_mm_max_epu8(v, full), v));
        };
        auto put = [&](uint8_t *o, __m128i bright, __m128i colour) { _mm_storeu_si128((__m128i *)o, _mm_unpacklo_epi8(bright, colour)), _mm_storeu_si128((__m128i *)(o + 16), _mm_unpackhi_epi8(bright, colour)); };
        if (fine_) {
            for (int y = 0; y < 8; y++) for (int x = 0; x < half; x += 16) {
                const int16_t *b = plane[0] + (y + 2) * step + x, *c = plane[1] + (y + 2) * step + x;
                put(out + (size_t)y * w_ + 2 * x, bytes(b, b + 8), bytes(c, c + 8));
            }
            for (int16_t *p : plane) memcpy(p, p + 8 * step, half * 4);
            return;
        }
        smooth(plane[0], floats_.data()), smooth(plane[1], floats_.data() + (size_t)half * 8);
        for (int16_t *p : plane) memcpy(p, p + 8 * step, half * 4);  // for the next: as they were, or better below
        const __m128 part = _mm_set1_ps(1 / 64.0f);
        for (int u = 0; u < blocks / 2; u++) {
            for (int b = 0; b < 4; b++) {
                const int16_t *c = &values_[(size_t)u * 256 + b * 64];
                const float *in = floats_.data() + (b < 2 ? u * 16 + b * 8 : half * 8 + u * 16);
                __m128 l[16];
                for (int y = 0; y < 8; y++, in += half) {
                    const __m128 p = _mm_loadu_ps(in), q = _mm_loadu_ps(in + 4);
                    if (b < 2) { l[y] = p, l[y + 8] = q; continue; }
                    const __m128 r = _mm_loadu_ps(in + 8), s = _mm_loadu_ps(in + 12);
                    l[y] = b == 2 ? _mm_shuffle_ps(p, q, 0x88) : _mm_shuffle_ps(p, q, 0xdd), l[y + 8] = b == 2 ? _mm_shuffle_ps(r, s, 0x88) : _mm_shuffle_ps(r, s, 0xdd);
                }
                both(l, l + 8, forward);
                for (int k = 0; k < 16; k++) {
                    const __m128 v = value(c + k * 4), q = _mm_mul_ps(_mm_loadu_ps(q_[b >> 1] + k * 4), to16);
                    const __m128 from = _mm_mul_ps(_mm_sub_ps(v, _mm_and_ps(_mm_cmple_ps(v, none), one)), q), to = _mm_mul_ps(_mm_add_ps(v, _mm_and_ps(_mm_cmpge_ps(v, none), one)), q);
                    __m128 &x = l[(k >> 1) + (k & 1) * 8];
                    x = _mm_min_ps(_mm_max_ps(_mm_mul_ps(x, part), from), to);
                }
                both(l, l + 8, pass);
                store(l, l + 8, part8[b], 8);
            }
            for (int y = 0; y < 8; y++) {
                const __m128i two = bytes(part8[2] + y * 8, part8[3] + y * 8);
                put(out + (size_t)y * w_ + u * 32, bytes(part8[0] + y * 8, part8[1] + y * 8), _mm_unpacklo_epi8(two, _mm_srli_si128(two, 8)));
            }
        }
    }

    // Each pixel of the 8 rows towards its eight neighbours in the plane, two rows and one place away, which are of its colour: (1 - how far
    // off / kAlike) squared says how much each counts, half that at the corners, and the pixel itself 1.
    void smooth(const int16_t *p, float *to) {
        const int half = w_ / 2, step = half + 16;
        const __m128i zero = _mm_setzero_si128(), most = _mm_set1_epi16(kAlike);
        const __m128 own = _mm_set1_ps(kAlike * kAlike / 64), scale = _mm_set1_ps(2048);
        for (int y = 2; y < kRows; y++) for (int x = 0; x < half; x += 8, to += 8) {
            const int16_t *at = p + y * step + x;
            const __m128i c = _mm_loadu_si128((const __m128i *)at);
            __m128i sum = zero, weight = zero;
            auto add = [&](const int16_t *n, int less) {
                const __m128i d = _mm_sub_epi16(_mm_loadu_si128((const __m128i *)n), c), like = _mm_slli_epi16(_mm_subs_epu16(most, _mm_max_epi16(d, _mm_sub_epi16(zero, d))), 5);
                const __m128i w = _mm_srli_epi16(_mm_mulhi_epu16(like, like), less);  // up to 6400
                weight = _mm_add_epi16(weight, w), sum = _mm_add_epi16(sum, _mm_mulhi_epi16(_mm_slli_epi16(d, 5), w));
            };
            add(at - 1, 0), add(at + 1, 0), add(at - 2 * step, 0), add(at - 2 * step - 1, 1), add(at - 2 * step + 1, 1);
            if (y + 2 < kRows) add(at + 2 * step, 0), add(at + 2 * step - 1, 1), add(at + 2 * step + 1, 1);
            auto half4 = [&](__m128i c, __m128i s, __m128i w) {
                return _mm_add_ps(_mm_cvtepi32_ps(_mm_srai_epi32(c, 16)), _mm_div_ps(_mm_mul_ps(_mm_cvtepi32_ps(_mm_srai_epi32(s, 16)), scale), _mm_add_ps(_mm_cvtepi32_ps(w), own)));
            };
            _mm_storeu_ps(to, half4(_mm_unpacklo_epi16(c, c), _mm_unpacklo_epi16(sum, sum), _mm_unpacklo_epi16(weight, zero)));
            _mm_storeu_ps(to + 4, half4(_mm_unpackhi_epi16(c, c), _mm_unpackhi_epi16(sum, sum), _mm_unpackhi_epi16(weight, zero)));
        }
    }
};

} // namespace ps3eye
