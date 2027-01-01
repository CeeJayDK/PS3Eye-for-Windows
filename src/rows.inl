// The steps of image.cpp that take most of the time, written once and compiled twice: for 8 pixels at a time with SSE2, which every PC that
// runs Windows 10 has, and with WIDE for 16 with AVX2. Processor::wide chooses. Both give the very same picture (eyetest compares them).
// image.cpp includes this; ROWS(name) is the version's name.

namespace ROWS(at) {
#ifdef WIDE
#define VX(op) _mm256_##op
typedef __m256i V;
typedef __m256 F;
inline V zeros() { return _mm256_setzero_si256(); }
inline void done() { _mm256_zeroupper(); }  // or older instructions after it are slow
inline V load(const void *p) { return _mm256_loadu_si256((const V *)p); }
inline void store(void *p, V v) { _mm256_storeu_si256((V *)p, v); }
inline void store8(uint8_t *p, V v) { _mm_storeu_si128((__m128i *)p, _mm256_castsi256_si128(_mm256_permute4x64_epi64(_mm256_packus_epi16(v, v), 0xD8))); }
inline V bytes(const uint8_t *p) { return _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)p)); }
inline V lower(V v) { return _mm256_cvtepu16_epi32(_mm256_castsi256_si128(v)); }
inline V upper(V v) { return _mm256_cvtepu16_epi32(_mm256_extracti128_si256(v, 1)); }
inline V lowerSigned(V v) { return _mm256_cvtepi16_epi32(_mm256_castsi256_si128(v)); }
inline V upperSigned(V v) { return _mm256_cvtepi16_epi32(_mm256_extracti128_si256(v, 1)); }
inline V join(V a, V b) { return _mm256_permute4x64_epi64(_mm256_packs_epi32(a, b), 0xD8); }
inline void storeTwo(void *p, V a, V b) { store(p, _mm256_permute2x128_si256(a, b, 0x20)), store((char *)p + sizeof(V), _mm256_permute2x128_si256(a, b, 0x31)); }  // from unpacklo and unpackhi
inline V pairs(const short *a, const short *b) { const __m128i u = _mm_loadu_si128((const __m128i *)a), v = _mm_loadu_si128((const __m128i *)b); return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(u, v)), _mm_unpackhi_epi16(u, v), 1); }
inline bool none(V v) { return _mm256_testz_si256(v, v) != 0; }
inline V evenBytes(const uint8_t *p) { return _mm256_permute4x64_epi64(_mm256_packus_epi16(_mm256_and_si256(load(p), _mm256_set1_epi16(255)), _mm256_and_si256(load(p + 32), _mm256_set1_epi16(255))), 0xD8); }
inline V oddBytes(const uint8_t *p) { return _mm256_permute4x64_epi64(_mm256_packus_epi16(_mm256_srli_epi16(load(p), 8), _mm256_srli_epi16(load(p + 32), 8)), 0xD8); }
inline void storeWoven(void *p, V a, V b) { storeTwo(p, _mm256_unpacklo_epi16(a, b), _mm256_unpackhi_epi16(a, b)); }
// Numbers out of a table, put together in registers: written one by one and read as one they would have to wait for each other.
inline F pickFloats(const float *t, const uint16_t *i) {
    return _mm256_setr_ps(t[i[0]], t[i[1]], t[i[2]], t[i[3]], t[i[4]], t[i[5]], t[i[6]], t[i[7]]);
}
inline V pickBytes(const uint8_t *t, const uint16_t *i) {
    auto half = [&](const uint16_t *j) { __m128i v = _mm_cvtsi32_si128(t[j[0]]); v = _mm_insert_epi8(v, t[j[1]], 2), v = _mm_insert_epi8(v, t[j[2]], 4), v = _mm_insert_epi8(v, t[j[3]], 6), v = _mm_insert_epi8(v, t[j[4]], 8), v = _mm_insert_epi8(v, t[j[5]], 10), v = _mm_insert_epi8(v, t[j[6]], 12); return _mm_insert_epi8(v, t[j[7]], 14); };
    return _mm256_inserti128_si256(_mm256_castsi128_si256(half(i)), half(i + 8), 1);
}
inline F pickFloats(const float *t, const int *i) { return _mm256_setr_ps(t[i[0]], t[i[1]], t[i[2]], t[i[3]], t[i[4]], t[i[5]], t[i[6]], t[i[7]]); }
inline F twiceLow(F v) { return _mm256_permutevar8x32_ps(v, _mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3)); }
inline F twiceHigh(F v) { return _mm256_permutevar8x32_ps(v, _mm256_setr_epi32(4, 4, 5, 5, 6, 6, 7, 7)); }
inline V toBits(F v) { return _mm256_castps_si256(v); }
inline F fromBits(V v) { return _mm256_castsi256_ps(v); }
struct Places { V at; };
inline Places placesOf(V n) { return {n}; }
inline V from(const short t[2][8], const Places &b) {
    const V at = _mm256_add_epi16(_mm256_mullo_epi16(b.at, _mm256_set1_epi16(0x0202)), _mm256_set1_epi16(0x0100));
    return _mm256_blend_epi16(_mm256_shuffle_epi8(_mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)t[0])), at), _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)t[1])), at), 0xAA);
}
struct Floats {
    F t[2];
    explicit Floats(const float v[2][8]) { t[0] = _mm256_loadu_ps(v[0]), t[1] = _mm256_loadu_ps(v[1]); }
    void get(const Places &b, F out[2]) const {
        const V l = lower(b.at), h = upper(b.at);
        out[0] = _mm256_blend_ps(_mm256_permutevar8x32_ps(t[0], l), _mm256_permutevar8x32_ps(t[1], l), 0xAA), out[1] = _mm256_blend_ps(_mm256_permutevar8x32_ps(t[0], h), _mm256_permutevar8x32_ps(t[1], h), 0xAA);
    }
};
#else
#define VX(op) _mm_##op
typedef __m128i V;
typedef __m128 F;
inline V zeros() { return _mm_setzero_si128(); }
inline void done() {}
inline V load(const void *p) { return _mm_loadu_si128((const V *)p); }
inline void store(void *p, V v) { _mm_storeu_si128((V *)p, v); }
inline void store8(uint8_t *p, V v) { _mm_storel_epi64((__m128i *)p, _mm_packus_epi16(v, v)); }
inline V bytes(const uint8_t *p) { return _mm_unpacklo_epi8(_mm_loadl_epi64((const V *)p), zeros()); }
inline V lower(V v) { return _mm_unpacklo_epi16(v, zeros()); }
inline V upper(V v) { return _mm_unpackhi_epi16(v, zeros()); }
inline V lowerSigned(V v) { return _mm_srai_epi32(_mm_unpacklo_epi16(v, v), 16); }
inline V upperSigned(V v) { return _mm_srai_epi32(_mm_unpackhi_epi16(v, v), 16); }
inline V join(V a, V b) { return _mm_packs_epi32(a, b); }
inline void storeTwo(void *p, V a, V b) { store(p, a), store((char *)p + sizeof(V), b); }
inline V pairs(const short *a, const short *b) { return _mm_unpacklo_epi16(_mm_loadl_epi64((const V *)a), _mm_loadl_epi64((const V *)b)); }
inline bool none(V v) { return _mm_movemask_epi8(_mm_cmpeq_epi8(v, zeros())) == 0xFFFF; }
inline V evenBytes(const uint8_t *p) { return _mm_packus_epi16(_mm_and_si128(load(p), _mm_set1_epi16(255)), _mm_and_si128(load(p + 16), _mm_set1_epi16(255))); }
inline V oddBytes(const uint8_t *p) { return _mm_packus_epi16(_mm_srli_epi16(load(p), 8), _mm_srli_epi16(load(p + 16), 8)); }
inline void storeWoven(void *p, V a, V b) { storeTwo(p, _mm_unpacklo_epi16(a, b), _mm_unpackhi_epi16(a, b)); }
inline F pickFloats(const float *t, const uint16_t *i) { return _mm_setr_ps(t[i[0]], t[i[1]], t[i[2]], t[i[3]]); }
inline F pickFloats(const float *t, const int *i) { return _mm_setr_ps(t[i[0]], t[i[1]], t[i[2]], t[i[3]]); }
inline F twiceLow(F v) { return _mm_unpacklo_ps(v, v); }
inline F twiceHigh(F v) { return _mm_unpackhi_ps(v, v); }
inline V toBits(F v) { return _mm_castps_si128(v); }
inline F fromBits(V v) { return _mm_castsi128_ps(v); }
inline V pickBytes(const uint8_t *t, const uint16_t *i) { return _mm_setr_epi16(t[i[0]], t[i[1]], t[i[2]], t[i[3]], t[i[4]], t[i[5]], t[i[6]], t[i[7]]); }
typedef Bins Places;
inline Places placesOf(V n) { return binsOf(n); }
inline V from(const short t[2][8], const Places &b) { return from8(t, b); }
typedef Halves Floats;
#endif
const int L = sizeof(V) / 2, H = L / 2;  // 16-bit and 32-bit numbers in one
inline V set16(int v) { return VX(set1_epi16)((short)v); }
inline V set32(int v) { return VX(set1_epi32)(v); }
inline F setf(float v) { return VX(set1_ps)(v); }
#ifdef WIDE
inline V both(V a, V b) { return _mm256_and_si256(a, b); }
inline V flip(V a, V b) { return _mm256_xor_si256(a, b); }
inline V either(V a, V b) { return _mm256_or_si256(a, b); }
inline V without(V not_, V a) { return _mm256_andnot_si256(not_, a); }
#else
inline V both(V a, V b) { return _mm_and_si128(a, b); }
inline V flip(V a, V b) { return _mm_xor_si128(a, b); }
inline V either(V a, V b) { return _mm_or_si128(a, b); }
inline V without(V not_, V a) { return _mm_andnot_si128(not_, a); }
#endif
inline V choose(V m, V a, V b) { return either(both(m, a), without(m, b)); }
inline F number(V v) { return VX(cvtepi32_ps)(v); }
inline V size16(V v) { return VX(max_epi16)(v, VX(sub_epi16)(zeros(), v)); }
inline V size32(V a) { const V s = VX(srai_epi32)(a, 31); return VX(sub_epi32)(flip(a, s), s); }
inline V over(V a, V b) { return VX(cvttps_epi32)(VX(div_ps)(number(a), number(b))); }
inline V joinTo65280(V a, V b) {  // 32 bits to 0-65280
    const V half = set32(32768), v = VX(min_epi16)(join(VX(sub_epi32)(a, half), VX(sub_epi32)(b, half)), set16(32512));
    return VX(add_epi16)(v, set16(-32768));
}
inline V joinTo65280InLane(V a, V b) {  // the same of two halves from unpacklo and unpackhi, whose order it undoes
    const V half = set32(32768);
    return VX(add_epi16)(VX(min_epi16)(VX(packs_epi32)(VX(sub_epi32)(a, half), VX(sub_epi32)(b, half)), set16(32512)), set16(-32768));
}
}  // namespace

void Processor::ROWS(denoise)(const uint8_t *bayer, int first, int to) {
    using namespace ROWS(at);
    const int w = w_, h = h_;
    int32_t *d = diff_.data() + 4, *hc = hist8_.data(), *sp = spat_.data();
    const V zero = zeros(), one16 = set16(1);
    for (int y = first; y < to; y++) {
        const float (*noise)[8] = noise_[y & 1];
        short widen[2][8];  // half a noise level, 8.8
        short within[2][8];
        float parts[2][8];
        for (int c = 0; c < 2; c++) for (int b = 0; b < 8; b++) widen[c][b] = (short)(noise[c][b] * 128), within[c][b] = (short)(noise[c][b] * 3), parts[c][b] = 1 / most_[y & 1][c][b];
        const uint8_t *lut = keepLut_[y & 1][0][0];
        uint32_t *counts = hist_[y & 1][0][0];
        const uint8_t *in = bayer + (size_t)y * w;
        const uint8_t *up = bayer + (size_t)(y >= 2 ? y - 2 : y + 2) * w, *dn = bayer + (size_t)(y + 2 < h ? y + 2 : y - 2) * w;
        uint16_t *st = state_.data() + (size_t)y * w;
        uint16_t *age = age_.data() + (size_t)y * w;
        const Floats noises(noise), pooled(pooled_[y & 1]), frames(most_[y & 1]), least(parts);
        short *drift = drift_.data() + (size_t)y * w;
        uint16_t *out = filtered_.data() + (size_t)y * w;
        for (; offRows_ <= (y + 2 < h ? y + 2 : h - 1); offRows_++) {
            const uint8_t *i8 = bayer + (size_t)offRows_ * w;
            const uint16_t *s16 = state_.data() + (size_t)offRows_ * w;
            short *o = off_.data() + (size_t)(offRows_ & 7) * (w + 8);
            for (int x = 0; x < w; x += L) store(o + x, VX(sub_epi16)(VX(slli_epi16)(bytes(i8 + x), 4), VX(srli_epi16)(load(s16 + x), 4)));
        }
        short pool[640 + 24], *pl = pool + 2;  // five rows' sum
        {
            const short *o[5];
            for (int k = 0; k < 5; k++) { const int r = y + k - 2; o[k] = off_.data() + (size_t)((r < 0 ? -r : r >= h ? 2 * (h - 1) - r : r) & 7) * (w + 8); }
            for (int x = 0; x < w; x += L) store(pl + x, VX(add_epi16)(VX(add_epi16)(VX(add_epi16)(load(o[0] + x), load(o[1] + x)), VX(add_epi16)(load(o[2] + x), load(o[3] + x))), load(o[4] + x)));
            pl[-1] = pl[1], pl[-2] = pl[2], pl[w] = pl[w - 2], pl[w + 1] = pl[w - 3];
        }
        for (int x : {0, 1, w - 2, w - 1}) {  // the sums below, for the pixels without neighbours on both sides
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
        }
        for (int x = 2; x < w - 2; x += L) {
            if (x > w - 2 - L) x = w - 2 - L;  // the last ones once more
            const V hist = load(st + x);
            const Places bins = placesOf(VX(srli_epi16)(hist, 13));
            const V limit = from(within, bins), wid = from(widen, bins), c = bytes(in + x);
            const V n[8] = {bytes(up + x - 2), bytes(up + x), bytes(up + x + 2), bytes(in + x - 2), bytes(in + x + 2), bytes(dn + x - 2), bytes(dn + x), bytes(dn + x + 2)};
            V sum = c, cnt = one16, all = c, sq[2] = {VX(unpacklo_epi16)(c, zero), VX(unpackhi_epi16)(c, zero)};
            sq[0] = VX(madd_epi16)(sq[0], sq[0]), sq[1] = VX(madd_epi16)(sq[1], sq[1]);
            for (int k = 0; k < 8; k++) {
                const V unlike = VX(cmpgt_epi16)(size16(VX(sub_epi16)(n[k], c)), limit);
                all = VX(add_epi16)(all, n[k]), sum = VX(add_epi16)(sum, without(unlike, n[k])), cnt = VX(add_epi16)(cnt, without(unlike, one16));
                if (k & 1) {
                    const V lo = VX(unpacklo_epi16)(n[k - 1], n[k]), hi = VX(unpackhi_epi16)(n[k - 1], n[k]);
                    sq[0] = VX(add_epi32)(sq[0], VX(madd_epi16)(lo, lo)), sq[1] = VX(add_epi32)(sq[1], VX(madd_epi16)(hi, hi));
                }
            }
            V held[2], mean9[2], apart[2];
            for (int k = 0; k < 2; k++) {
                auto half = [&](V v) { return k ? VX(unpackhi_epi16)(v, zero) : VX(unpacklo_epi16)(v, zero); };
                const V A = half(all), s = half(hist);
                // * 256 / 81 as a multiplication by 2^38 / 81, exact below 2^29
                const V v9 = VX(slli_epi32)(VX(sub_epi32)(VX(add_epi32)(VX(slli_epi32)(sq[k], 3), sq[k]), VX(madd_epi16)(A, A)), 8), by81 = set32((int)3393554407u);
                const V q0 = VX(srli_epi64)(VX(mul_epu32)(v9, by81), 38), q1 = VX(srli_epi64)(VX(mul_epu32)(VX(srli_epi64)(v9, 32), by81), 38);
                const V var = VX(slli_epi32)(either(q0, VX(slli_epi64)(q1, 32)), 8);
                const V sd = VX(cvttps_epi32)(VX(sqrt_ps)(number(var))), mean = VX(cvttps_epi32)(VX(mul_ps)(number(VX(slli_epi32)(A, 8)), setf(0.11111112f)));  // a ninth rounded up: exact below 2^22
                const V spread = VX(add_epi32)(VX(srli_epi32)(VX(add_epi32)(VX(slli_epi32)(sd, 2), sd), 2), half(wid));
                const V lo = VX(sub_epi32)(mean, spread), hi = VX(add_epi32)(mean, spread);
                held[k] = choose(VX(cmpgt_epi32)(lo, s), lo, choose(VX(cmpgt_epi32)(s, hi), hi, s));
                mean9[k] = over(VX(slli_epi32)(half(sum), 8), half(cnt));
                apart[k] = VX(sub_epi32)(VX(slli_epi32)(half(c), 8), s);
            }
            storeTwo(hc + x, held[0], held[1]), storeTwo(sp + x, mean9[0], mean9[1]), storeTwo(d + x, apart[0], apart[1]);
        }
        d[-4] = d[4], d[-3] = d[3], d[-2] = d[2], d[-1] = d[1];
        d[w] = d[w - 2], d[w + 1] = d[w - 1], d[w + 2] = d[w - 4], d[w + 3] = d[w - 3];
        const V most = set32(255);
        const F one = setf(1), perKeep = setf((float)(keepTop_ ? keepTop_ : 1)), sign = setf(-0.0f);
        for (int x = 0; x < w; x += L) {
            const V light = VX(srli_epi16)(load(st + x), 13), ages = load(age + x), drifts = load(drift + x);
            const Places bins = placesOf(light);
            F noiseOf[2], pooledOf[2], full[2], leastOf[2], slow[2];
            noises.get(bins, noiseOf), pooled.get(bins, pooledOf), frames.get(bins, full), least.get(bins, leastOf);
            V alone[2], change[2];
            for (int k = 0; k < 2; k++) {
                const int at = x + H * k;
                const V a = load(d + at - 2), b = load(d + at), c = load(d + at + 2);
                V ma = VX(srai_epi32)(VX(add_epi32)(VX(add_epi32)(size32(a), size32(c)), VX(slli_epi32)(size32(b), 1)), 10);  // /4 weights, /256 fixed point
                alone[k] = ma = choose(VX(cmpgt_epi32)(ma, most), most, ma);
                // The mean of 5 x 5 pixels has a fifth of one pixel's noise, so faint changes stand out in it.
                const short *p = pl + at;
                static const short nil[16] = {};
                const F sum25 = number(VX(add_epi32)(VX(add_epi32)(VX(madd_epi16)(pairs(p - 2, p - 1), one16), VX(madd_epi16)(pairs(p + 1, p + 2), one16)), VX(madd_epi16)(pairs(p, nil), one16)));
                // One frame's mean is still too noisy to tell a small change from noise without many false alarms, each of which makes
                // the average younger. Over the last frames noise cancels out and a change doesn't, so there it shows for certain.
                const F past = number(k ? upperSigned(drifts) : lowerSigned(drifts));  // sum25 / 4
                slow[k] = VX(add_ps)(past, VX(mul_ps)(VX(sub_ps)(VX(mul_ps)(sum25, setf(0.25f)), past), setf(kSlowPart)));
                const F stands = VX(max_ps)(VX(mul_ps)(VX(andnot_ps)(sign, sum25), setf(kPool)), VX(mul_ps)(VX(andnot_ps)(sign, slow[k]), setf(4 * kSlow)));
                // An average that is young is noisy itself, so differences to it say less.
                const F young = pickFloats(ageScale_, age + at);
                const F wide = VX(sub_ps)(VX(mul_ps)(VX(mul_ps)(stands, young), pooledOf[k]), VX(mul_ps)(setf(kOff), noiseOf[k]));
                change[k] = VX(cvttps_epi32)(VX(min_ps)(VX(max_ps)(wide, VX(mul_ps)(VX(mul_ps)(number(ma), young), setf(kAlone))), setf(255)));
            }
            // Where in lut and counts: by column, brightness and size.
            const V base = VX(add_epi16)(VX(slli_epi16)(light, 8), set32(2048 << 16));
            alignas(32) uint16_t c16[L], k16[L];
            store(c16, VX(add_epi16)(base, join(alone[0], alone[1]))), store(k16, VX(add_epi16)(base, join(change[0], change[1])));
            for (int k = 0; k < L; k++) counts[c16[k]]++;
            const V kept = pickBytes(lut, k16), cur = VX(slli_epi16)(bytes(in + x), 8), was16 = load(st + x);
            V newAge[2], newDrift[2], value[2];
            for (int k = 0; k < 2; k++) {
                auto half = [&](V v) { return number(k ? upper(v) : lower(v)); };
                // Kalman's idea: the surer the average is, the less a new frame counts. After a movement 1/2, then 1/3 and so on, so the
                // average is calm as soon as it can be; most_ keeps it following slow changes. What moves makes it unsure again.
                // A sure pixel takes the raw sample, sharp; one that moves or is unsure, the spatial estimate.
                const F still = VX(div_ps)(half(kept), perKeep), was = VX(mul_ps)(half(ages), setf(0.125f));
                newDrift[k] = VX(cvtps_epi32)(VX(mul_ps)(slow[k], still));
                const F now = VX(min_ps)(VX(add_ps)(VX(mul_ps)(was, still), one), full[k]), part = VX(div_ps)(one, now);
                newAge[k] = VX(cvtps_epi32)(VX(mul_ps)(now, setf(8)));
                const F C = half(cur), S = number(load(sp + x + H * k)), limited = number(load(hc + x + H * k));
                // The limits keep what has gone from trailing, but one frame's noise is in them and they cut off fine detail. Where
                // nothing moves, an average of more than 4 frames is let out of them, all the way as it gets older.
                const F out4 = VX(mul_ps)(still, VX(max_ps)(VX(setzero_ps)(), VX(sub_ps)(one, VX(mul_ps)(part, setf(4)))));
                const F old = VX(add_ps)(limited, VX(mul_ps)(VX(sub_ps)(half(was16), limited), out4));
                const F blur = VX(max_ps)(VX(sub_ps)(one, still), VX(mul_ps)(VX(sub_ps)(part, leastOf[k]), setf(2)));
                const F sample = VX(add_ps)(C, VX(mul_ps)(VX(sub_ps)(S, C), VX(min_ps)(blur, one)));
                value[k] = VX(cvtps_epi32)(VX(add_ps)(old, VX(mul_ps)(VX(sub_ps)(sample, old), part)));
            }
            store(drift + x, join(newDrift[0], newDrift[1]));
            store(age + x, join(newAge[0], newAge[1]));
            store(st + x, joinTo65280(value[0], value[1]));
        }
        if (squeezed_ && !(y & 6)) for (int x = 4 + (y >> 3 & 7); x < w - 4; x += 15) if (age[x] >= 32) {  // see sharedOf_
            const int c = x & 1, b = st[x] >> 13;
            const float r = abs(pl[x - 2] + pl[x - 1] + pl[x] + pl[x + 1] + pl[x + 2]) * ageScale_[age[x]] * pooled_[y & 1][c][b] * sharedOf_[y & 1][c] / noise[c][b];
            sharing_[y & 1][c][(std::min)((int)(r * 32), 255)]++;
        }
        liftRow(st, out, w, y);
    }
    done();
}

// Where the average is young, behind and in what moves, a pixel takes the mean of others in this frame whose surroundings look the same
// (non-local means, Buades 2005). A cell of 2 x 2 pixels decides for all four colours, and by the 3 x 3 cells around it: 36 pixels tell
// likeness from grain far better than one does. Searched are 5 x 5 cells. From the untouched frame: taking off the rows' offsets
// disturbs rows in which something moves. Cells are done in blocks of 16, rows of cells need the three below them.
void Processor::ROWS(patches)(const uint8_t *bayer, int ready) {
    using namespace ROWS(at);
    enum { R = 2, Side = 2 * R + 1, Block = 16, Pad = 32, Most = 320 };
    const int w = w_, h = h_, cw = w / 2, ch = h / 2, W = cw + 2 * Pad;
    auto plane = [&](int k, int c) { k = k < 0 ? -k : k >= ch ? 2 * (ch - 1) - k : k; return planes_.data() + (size_t)(k * 6 + c) * W + Pad; };
    const V zero = zeros();
    for (; split_ < ready / 2; split_++) for (int r = 0; r < 2; r++) {  // each colour a picture of its own
        const uint8_t *in = bayer + (size_t)(2 * split_ + r) * w;
        uint8_t *a = plane(split_, 2 * r), *b = plane(split_, 2 * r + 1);
        for (int x = 0; x < cw; x += 2 * L) store(a + x, evenBytes(in + 2 * x)), store(b + x, oddBytes(in + 2 * x));
        for (uint8_t *p : {a, b}) for (int x = 1; x <= R + 2; x++) p[-x] = p[x], p[cw - 1 + x] = p[cw - 1 - x];
        // What the other green is at a green pixel: the mean of the four around it, of the cells before (4: at the first green) or after (5).
        const int k = split_ - r, last = split_ == ch - 1;
        if (!r) continue;
        auto four = [&](uint8_t *to, const uint8_t *above, const uint8_t *below, int left) {
            for (int x = -L; x < cw + L; x += L) store8(to + x, VX(srli_epi16)(VX(add_epi16)(VX(add_epi16)(VX(add_epi16)(bytes(above + x + left), bytes(above + x + left + 1)), VX(add_epi16)(bytes(below + x + left), bytes(below + x + left + 1))), set16(2)), 2));
        };
        four(plane(split_, 4), plane(split_ ? split_ - 1 : 0, 3), plane(split_, 3), -1);
        if (split_) four(plane(k, 5), plane(k, 0), plane(split_, 0), 0);
        if (last) four(plane(split_, 5), plane(split_, 0), plane(split_, 0), 0);
    }
    for (; calmed_ < h && (calmed_ / 2 + R + 2 < ch ? calmed_ / 2 + R + 2 : ch) <= ready / 2; calmed_ += 2) {
        const int k = calmed_ / 2;
        const uint16_t *age = age_.data() + (size_t)2 * k * w, *st = state_.data() + (size_t)2 * k * w;
        // Only where a quarter of a block's pixels are young: a single one is mostly a false alarm.
        int runs[Most / Block / 2 + 1][2], n = 0;
        for (int x = 0; x < cw; x += Block) {
            int young = 0;
            V count = zero;
            for (int i = 0; i < 2 * Block; i += L) count = VX(sub_epi16)(count, VX(add_epi16)(VX(cmpgt_epi16)(set16(kYoung), load(age + 2 * x + i)), VX(cmpgt_epi16)(set16(kYoung), load(age + 2 * x + w + i))));
            alignas(32) short each[L];
            store(each, count);
            for (short e : each) young += e;
            if (young < Block) continue;
            if (n && runs[n - 1][1] == x) runs[n - 1][1] = x + Block; else runs[n][0] = x, runs[n++][1] = x + Block;
        }
        const uint8_t *around[2 * R + 3][6], **me = around[R + 1];  // the planes of the rows around
        for (int i = 0; i < 2 * R + 3; i++) for (int c = 0; c < 6; c++) around[i][c] = plane(k + i - R - 1, c);
        for (int run = 0; run < n; run++) {
            const int x0 = runs[run][0], x1 = runs[run][1];
            alignas(32) short num[6][Most];
            alignas(32) uint16_t den[Most], best[Most], noise[Most], scale[Most], grain[Most];
            for (int x = x0; x < x1; x++) { const int l = (st[2 * x + 1] + st[2 * x + w]) >> 9; noise[x] = patchNoise_[l], scale[x] = patchScale_[l], grain[x] = patchGrain_[l]; }
            for (int x = x0; x < x1; x += L) { store(den + x, zero), store(best + x, set16(4)); for (auto &v : num) store(v + x, zero); }
            int from[3], to[3];  // the rows' sums that are still missing; the others are there from the row before
            for (int j = 0; j < 3; j++) {
                const int at = k + j - 1; from[j] = x1, to[j] = x0;
                for (int x = x0; x < x1; x += Block) if (nearAt_[at & 3][x / Block] != at) { nearAt_[at & 3][x / Block] = at; if (x < from[j]) from[j] = x; to[j] = x + Block; }
            }
            for (int o = 0; o < Side * Side; o++) {
                const int dy = o / Side - R, dx = o % Side - R;
                if (!dy && !dx) continue;
                const uint16_t *sum[3];
                for (int j = 0; j < 3; j++) {
                    const int at = k + j - 1, x2 = to[j];
                    uint16_t *t = near_.data() + (size_t)(o * 4 + (at & 3)) * W + Pad; sum[j] = t;
                    if (from[j] >= x2) continue;
                    alignas(32) uint16_t squares[Most + 2 * Pad], *d = squares + Pad;  // of the four colours' differences, at most 65535
                    const uint8_t *a[4], *b[4];
                    for (int c = 0; c < 4; c++) a[c] = around[R + j][c], b[c] = around[R + j + dy][c] + dx;
                    for (int x = from[j] - L; x < x2 + L; x += L) {
                        V q = zero;
                        for (int c = 0; c < 4; c++) { const V e = VX(sub_epi16)(bytes(a[c] + x), bytes(b[c] + x)); q = VX(adds_epu16)(q, VX(mullo_epi16)(e, e)); }
                        store(d + x, q);
                    }
                    for (int x = from[j]; x < x2; x += L) store(t + x, VX(adds_epu16)(VX(adds_epu16)(load(d + x - 1), load(d + x)), load(d + x + 1)));
                }
                const uint8_t *you[6];
                for (int c = 0; c < 6; c++) you[c] = around[R + 1 + dy][c] + dx;
                for (int x = x0; x < x1; x += L) {
                    const V more = VX(subs_epu16)(VX(adds_epu16)(VX(adds_epu16)(load(sum[0] + x), load(sum[1] + x)), load(sum[2] + x)), load(noise + x));
                    const V like = VX(slli_epi16)(VX(subs_epu16)(set16(256), VX(mulhi_epu16)(more, load(scale + x))), 4), m = VX(mulhi_epu16)(like, like);  // 0 to 256
                    if (none(m)) continue;
                    store(den + x, VX(add_epi16)(load(den + x), m)), store(best + x, VX(max_epi16)(load(best + x), m));
                    const V m6 = VX(slli_epi16)(m, 6);
                    for (int c = 0; c < 6; c++) store(num[c] + x, VX(adds_epi16)(load(num[c] + x), VX(mulhi_epi16)(VX(slli_epi16)(VX(sub_epi16)(bytes(you[c] + x), bytes(me[c] + x)), 6), m6)));
                }
            }
            alignas(32) uint16_t mean[2][2 * Most], shown[2 * Most];
            for (int x = x0; x < x1; x += L) {  // itself counts as much as the one most like it
                const V all = VX(add_epi16)(load(den + x), load(best + x));
                const F a = VX(div_ps)(setf(4096), number(lower(all))), b = VX(div_ps)(setf(4096), number(upper(all)));
                V lo[6], hi[6];
                for (int c = 0; c < 6; c++) {
                    const V v = VX(slli_epi16)(bytes(me[c] + x), 8), s = load(num[c] + x);
                    lo[c] = VX(add_epi32)(lower(v), VX(cvtps_epi32)(VX(mul_ps)(number(lowerSigned(s)), a))), hi[c] = VX(add_epi32)(upper(v), VX(cvtps_epi32)(VX(mul_ps)(number(upperSigned(s)), b)));
                }
                // Each green so far is a mean of its own, and where the two come out a little different the picture gets a mesh. So they go to
                // what both say, by no more than such means differ by chance: fine detail, which is the same difference, stays.
                auto meet = [&](V v, V other, V grains, V own, V all) {
                    const V half = VX(srai_epi32)(VX(sub_epi32)(other, v), 1), most = VX(cvtps_epi32)(VX(mul_ps)(number(grains), VX(sqrt_ps)(VX(div_ps)(number(own), number(all)))));
                    const V size = size32(half), s = VX(srai_epi32)(half, 31), by = choose(VX(cmpgt_epi32)(size, most), most, size);
                    return VX(add_epi32)(v, VX(sub_epi32)(flip(by, s), s));
                };
                const V g = load(grain + x), own = load(best + x);
                for (int c : {0, 3}) lo[c] = meet(lo[c], lo[c ? 5 : 4], lower(g), lower(own), lower(all)), hi[c] = meet(hi[c], hi[c ? 5 : 4], upper(g), upper(own), upper(all));
                V out[4];
                for (int c = 0; c < 4; c++) out[c] = joinTo65280(lo[c], hi[c]);
                storeWoven(mean[0] + 2 * x, out[0], out[1]), storeWoven(mean[1] + 2 * x, out[2], out[3]);
            }
            for (int r = 0; r < 2; r++) {
                liftRow(mean[r] + 2 * x0, shown + 2 * x0, 2 * (x1 - x0), r);
                uint16_t *f = filtered_.data() + (size_t)(2 * k + r) * w;
                const uint16_t *g = age + (size_t)r * w;
                for (int x = 2 * x0; x < 2 * x1; x += L) {
                    // kYoung - age, of kYoung - 8: all of it at one frame, nothing from kYoung / 8 frames on
                    const V part = VX(mullo_epi16)(VX(subs_epu16)(set16(kYoung), load(g + x)), set16(32767 / (kYoung - 8))), a = load(f + x);
                    const V d = VX(sub_epi16)(VX(srli_epi16)(load(shown + x), 1), VX(srli_epi16)(a, 1));
                    store(f + x, VX(add_epi16)(a, VX(slli_epi16)(VX(mulhi_epi16)(d, part), 2)));
                }
            }
        }
    }
    done();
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
static void ROWS(bent)(const short *const p[7], int w, short *out, short *work, int pull) {
    using namespace ROWS(at);
    short *own = work + 16, *both = own + w + 32, *bend = both + w + 32;
    auto add = [](V a, V b) { return VX(add_epi16)(a, b); };
    for (int x = -5; x < w + 5; x += L) {
        const V m = load(p[3] + x), o = VX(sub_epi16)(add(m, m), add(load(p[1] + x), load(p[5] + x)));
        const V t = VX(sub_epi16)(add(load(p[2] + x), load(p[4] + x)), add(load(p[0] + x), load(p[6] + x)));  // twice the other's
        const V e = VX(sub_epi16)(t, add(o, o)), o8 = VX(slli_epi16)(o, 3);
        store(bend + x, o);
        store(own + x, VX(mulhi_epi16)(o8, add(o, o))), store(both + x, VX(mulhi_epi16)(o8, add(e, e)));  // in 64 square codes, rounded down
    }
    // The slope less 1, Q15, is 32768 x both / (2 x own + 2 x `pull` square codes): grain bends at random, and that pulls it to 1 where there is
    // little else. 4 x (pull / 64 + 1.5) and the half below: half of the last digit for each of the three. What is over 1 the packing cuts off.
    const V none = VX(set1_epi16)((short)(pull / 16 + 6)), one = VX(set1_epi16)(1), half = VX(set1_epi16)(-32768), zero = zeros();
    for (int x = -3; x < w + 3; x += L) {
        auto three = [&](const short *v) { return VX(adds_epi16)(VX(adds_epi16)(load(v + x - 2), load(v + x)), load(v + x + 2)); };
        const V n = add(VX(slli_epi16)(three(own), 2), none), c = add(three(both), one);
        auto slope = [](V c, V n) { return VX(cvtps_epi32)(VX(div_ps)(VX(cvtepi32_ps)(c), VX(cvtepi32_ps)(n))); };
        const V k = VX(packs_epi32)(slope(VX(unpacklo_epi16)(half, c), VX(unpacklo_epi16)(n, zero)), slope(VX(unpackhi_epi16)(half, c), VX(unpackhi_epi16)(n, zero)));
        const V m = load(p[3] + x), v = VX(sub_epi16)(add(m, m), add(load(p[2] + x), load(p[4] + x))), o = load(bend + x);
        store(out + x, VX(sub_epi16)(VX(sub_epi16)(add(v, v), o), VX(mulhi_epi16)(add(o, o), k)));
    }
}

// The rest of toGreen(): the two guesses weighted, for the row's coloured pixels, which are its even (0) or odd ones (1).
template <int colour>
void Processor::ROWS(mix)(int y, const short *const now[2], const short *const was[2], const short *along, const short *above, const short *here, const short *below) {
    using namespace ROWS(at);
    const int w = w_;
    const int n = w / 2;
    const uint16_t *raw = mosaic() + (size_t)y * w;
    short *g = &own_g_[(size_t)(y & 7) * (n + 16) + 1], *d = &own_d_[(size_t)(y & 7) * (n + 16) + 1];
    const F four = VX(set1_ps)(4), part = VX(set1_ps)(0.125f);
    for (int k = 0; k < n; k += L) {
        V green[2], own[2];
        for (int i = 0; i < 2; i++) {
            const int x = 2 * k + L * i;
            auto each2 = [&](V v) { return VX(srai_epi32)(colour ? v : VX(slli_epi32)(v, 16), 16); };
            auto less = [&](const short *a, const short *b, const short *c) {  // green less colour, times 128
                const V m = load(b + x);
                return VX(cvtepi32_ps)(each2(VX(subs_epi16)(VX(subs_epi16)(VX(adds_epi16)(load(a + x), load(c + x)), m), m)));
            };
            auto change = [&](int i) {
                const F v = VX(cvtepi32_ps)(each2(VX(adds_epi16)(load(now[i] + x), load(was[i] + x))));
                return VX(add_ps)(VX(mul_ps)(v, v), four);
            };
            const F a = change(1), b = change(0), v = VX(add_ps)(VX(mul_ps)(a, less(along - 1, along, along + 1)), VX(mul_ps)(b, less(above, here, below)));
            const V c = load(raw + x);
            own[i] = VX(srli_epi32)(VX(add_epi32)(colour ? VX(srli_epi32)(c, 16) : VX(srli_epi32)(VX(slli_epi32)(c, 16), 16), VX(set1_epi32)(8)), 4);
            green[i] = VX(add_epi32)(own[i], VX(cvtps_epi32)(VX(mul_ps)(VX(div_ps)(v, VX(add_ps)(a, b)), part)));
        }
        const V v = VX(min_epi16)(VX(max_epi16)(join(green[0], green[1]), zeros()), VX(set1_epi16)(4080));
        store(g + k, v), store(d + k, VX(sub_epi16)(join(own[0], own[1]), v));
    }
    g[-1] = g[0], g[n] = g[n - 1], d[-1] = d[0], d[n] = d[n - 1];
}

void Processor::ROWS(toGreen)(int y) {
    using namespace ROWS(at);
    const int w = w_, h = h_, P = 16, W = w + 2 * P;
    auto mirror = [h](int r) { return r < 0 ? -r : r >= h ? 2 * (h - 1) - r : r; };  // keeps the Bayer pattern
    for (; padded_ <= (std::min)(y + 4, h - 1); padded_++) {
        const uint16_t *s = mosaic() + (size_t)padded_ * w;
        short *q = &bayer_[(size_t)(padded_ & 7) * W + P];
        for (int x = 0; x < w; x += L) store(q + x, VX(srli_epi16)(VX(adds_epu16)(load(s + x), VX(set1_epi16)(16)), 5));
        for (int k = 1; k <= P; k++) q[-k] = q[k], q[w - 1 + k] = q[w - 1 - k];
    }
    // work_: along the row; along the columns in the last 4 rows; how much each changes there, over 3 pixels, in the last 2 rows
    short *along = &work_[P], *changes = along + 5 * W;
    auto down = [&](int r) { return along + (size_t)(1 + (mirror(r) & 3)) * W; };
    const short *p[7];
    for (int i = 0; i < 7; i++) p[i] = &bayer_[(size_t)(y & 7) * W + P + i - 3];
    ROWS(bent)(p, w, along, bends_.data(), pull(400));
    for (int r = y ? y + 1 : 0; r <= (std::min)(y + 1, h - 1); r++) {
        for (int i = 0; i < 7; i++) p[i] = &bayer_[(size_t)(mirror(r + i - 3) & 7) * W + P];
        ROWS(bent)(p, w, down(r), bends_.data(), pull(400));
    }
    const short *above = down(y - 1), *here = down(y), *below = down(y + 1);
    short *was[2], *now[2];
    for (int k = 0; k < 2; k++) {
        now[k] = changes + (size_t)(2 * k + (y & 1)) * W, was[k] = y ? changes + (size_t)(2 * k + (~y & 1)) * W : now[k];
        alignas(32) short one[640 + 32];
        for (int x = -1; x < w + 1; x += L) {
            const V a = load(k ? above + x : along + x - 1), b = load(k ? below + x : along + x + 1);
            store(one + 8 + x, VX(srai_epi16)(VX(max_epi16)(VX(subs_epi16)(a, b), VX(subs_epi16)(b, a)), 2));
        }
        for (int x = 0; x < w; x += L) store(now[k] + x, VX(add_epi16)(VX(add_epi16)(load(one + 7 + x), load(one + 9 + x)), load(one + 8 + x)));
    }
    y & 1 ? ROWS(mix)<0>(y, now, was, along, above, here, below) : ROWS(mix)<1>(y, now, was, along, above, here, below);
    done();
}

// How much this row's colour, red or blue, changes for each step its green changes, from the bends of both (their Laplacians) in the
// 3 x 2 cells around. Where green and red change alike that is 1, as the sharp demosaic took for granted everywhere; at the edge of a
// coloured thing it is not, and there the difference to green jumps and gave false colours. From "minimized-Laplacian residual
// interpolation" (Kiku, Monno, Tanaka and Okutomi 2014), made cheap: compare.py has both. Needs the greens of row y + 2.
void Processor::ROWS(slopes)(int y) {
    using namespace ROWS(at);
    const int n = w_ / 2, which = y & 1;
    auto row = [&](const std::vector<short> &v, int r) { return &v[(size_t)((r < 0 ? -r : r >= h_ ? 2 * (h_ - 1) - r : r) & 7) * (n + 16) + 1]; };
    int *both = products_[which].data() + 1, *green = both + n + 16;
    alignas(32) int now[2][320 + 16];
    const short *d[3], *g[3];
    for (int i = 0; i < 3; i++) d[i] = row(own_d_, y + 2 * i - 2), g[i] = row(own_g_, y + 2 * i - 2);
    auto bend = [](const short *const *v, int x) {
        const V m = load(v[1] + x);
        return VX(sub_epi16)(VX(slli_epi16)(m, 2), VX(add_epi16)(VX(add_epi16)(load(v[0] + x), load(v[2] + x)), VX(add_epi16)(load(v[1] + x - 1), load(v[1] + x + 1))));
    };
    for (int x = 0; x < n; x += L) {
        const V b = bend(g, x), a = VX(srai_epi16)(bend(d, x), 1);  // half, so that six fit
        for (int k = 0; k < 2; k++) {
            const V m = k ? b : a, lo = VX(mullo_epi16)(m, b), hi = VX(mulhi_epi16)(m, b);
            storeTwo(now[k] + 4 + x, VX(unpacklo_epi16)(lo, hi), VX(unpackhi_epi16)(lo, hi));
        }
    }
    for (auto &v : now) v[3] = v[4], v[n + 4] = v[n + 3];
    if (y < 2) std::fill(both - 1, both + n + 1, 0), std::fill(green - 1, green + n + 1, 0);  // no row above
    short *to = slope_[which].data();
    // Grain bends both at random. pull() square codes of nothing pull the slope to 1 where there is little else. Over 1 more or less the packing cuts off.
    const F none = VX(set1_ps)(pull(100) * 256.0f), q16 = VX(set1_ps)(65536);
    for (int x = 0; x < n; x += L) {
        V s[2];
        for (int i = 0; i < 2; i++) {
            auto sum = [&](int k, int *before) {
                const int *v = now[k] + 4 + x + H * i;
                const V t = VX(add_epi32)(VX(add_epi32)(load(v - 1), load(v + 1)), load(v)), all = VX(add_epi32)(t, load(before + x + H * i));
                store(before + x + H * i, t);
                return VX(cvtepi32_ps)(all);
            };
            s[i] = VX(cvtps_epi32)(VX(div_ps)(VX(mul_ps)(sum(0, both), q16), VX(add_ps)(sum(1, green), none)));
        }
        store(to + x, join(s[0], s[1]));
    }
    done();
}

// Second half: the row's green, and red and blue, which follow the green by slopes() instead of one to one: the colour of the pixels around
// + slope x (the green here - the green there). raw: the row itself; g, d: the green and the colour less green of the cells above, in the row
// and below; own, other: slopes less 1 of the row's own colour and of the other one.
static void ROWS(colours)(const uint16_t *raw, const short *const g[3], const short *const d[3], const short *own, const short *other, int odd, int w, Row &o) {
    using namespace ROWS(at);
    uint16_t *mine = odd ? o.b : o.r, *theirs = odd ? o.r : o.b;
    const int left = odd ? 0 : -1, side = odd ? -1 : 1;  // the cell with the own colour before a green pixel; the one beside a coloured pixel
    auto add = [](V a, V b) { return VX(add_epi16)(a, b); };
    auto part = [](V v, V slope) { return VX(add_epi16)(VX(slli_epi16)(VX(mulhi_epi16)(v, slope), 1), VX(srli_epi16)(VX(mullo_epi16)(v, slope), 15)); };  // v x slope, Q15
    auto put = [&](uint16_t *to, V green, V coloured) {  // on the green pixels and the others, four times their value
        auto end = [](V v) { return VX(srli_epi16)(VX(add_epi16)(VX(min_epi16)(VX(max_epi16)(v, zeros()), VX(set1_epi16)(4 * 4080)), VX(set1_epi16)(2)), 2); };
        green = end(green), coloured = end(coloured);
        const V a = odd ? coloured : green, b = odd ? green : coloured;
        storeWoven(to, a, b);
    };
    for (int k = 0; k < w / 2; k += L) {
        auto each2 = [&](V v) { return VX(srli_epi32)(VX(add_epi32)(odd ? VX(srli_epi32)(v, 16) : VX(srli_epi32)(VX(slli_epi32)(v, 16), 16), VX(set1_epi32)(8)), 4); };
        const V here = VX(slli_epi16)(join(each2(load(raw + 2 * k)), each2(load(raw + 2 * k + L))), 2), at = load(g[1] + k), at4 = VX(slli_epi16)(at, 2);  // green
        auto beside = [&](const short *v) { const V s = add(load(v + k + left), load(v + k + left + 1)); return add(s, s); };
        auto updown = [&](const short *const *v, int k) { return add(load(v[0] + k), load(v[2] + k)); };
        const V a = load(own + k), b = load(other + k), dv = updown(d, k), gv = updown(g, k);
        auto follow = [&](V green, V less, V there, V slope) { return VX(adds_epi16)(add(green, less), part(VX(sub_epi16)(green, there), slope)); };
        put(mine + 2 * k, follow(here, beside(d[1]), beside(g[1]), a), VX(slli_epi16)(add(at, load(d[1] + k)), 2));
        put(o.g + 2 * k, here, at4);
        put(theirs + 2 * k, follow(here, add(dv, dv), add(gv, gv), b), follow(at4, add(dv, updown(d, k + side)), add(gv, updown(g, k + side)), b));
    }
    done();
}

// LumaSharpen, by CeeJay.dk (SweetFX, MIT licence): what a pixel's brightness differs from its blurred surroundings is added to it, up to
// a limit. The very sums his shader makes, which reads between the pixels to get several with one look (eyetest compares them).
// On the processor: a graphics card needs 1 to 2.5 ms to get the picture, and give it back, in which this has long been done.
void Processor::ROWS(sharpen)(int y, uint16_t *out) const {
    using namespace ROWS(at);
    const int w = w_;
    const Tables &t = t_;
    const uint16_t *in = &lines_[(size_t)w * 3 * (2 + (y & 7))], *l[5];
    for (int i = -2; i <= 2; i++) l[i + 2] = &lumas_[(size_t)((std::min)((std::max)(y + i, 0), h_ - 1) & 7) * (w + 16) + 8];
    const V most = VX(set1_epi16)((short)(std::min)(t.most, 32767)), least = VX(sub_epi16)(zeros(), most);
    for (int x = 0; x < w; x += L) {
        const V c = load(l[2] + x);
        auto to = [&](int dx, int dy) { return VX(sub_epi16)(c, load(l[2 + dy] + x + dx)); };
        auto four = [&](int dx, int dy) { return VX(add_epi16)(VX(add_epi16)(to(dx, dy), to(-dx, -dy)), VX(add_epi16)(to(dy, -dx), to(-dy, dx))); };  // turned by 90 degrees; at most 32764
        V lo = VX(set1_epi32)(4096), hi = lo;
        auto add = [&](V v, short k) {
            const V a = VX(mullo_epi16)(v, VX(set1_epi16)(k)), b = VX(mulhi_epi16)(v, VX(set1_epi16)(k));
            lo = VX(add_epi32)(lo, VX(unpacklo_epi16)(a, b)), hi = VX(add_epi32)(hi, VX(unpackhi_epi16)(a, b));
        };
        add(four(1, 0), t.tap[0]), add(four(1, 1), t.tap[1]);
        if (t.sharpen == 2) add(four(2, 0), t.tap[2]), add(four(2, 1), t.tap[3]);
        V s = VX(min_epi16)(VX(max_epi16)(VX(packs_epi32)(VX(srai_epi32)(lo, 13), VX(srai_epi32)(hi, 13)), least), most);
        if (onlySharpening) s = VX(adds_epi16)(s, s), s = VX(adds_epi16)(s, s);
        const V more = VX(max_epi16)(s, zeros()), less = VX(sub_epi16)(more, s);
        for (int k = 0; k < 3; k++) {
            const V v = VX(subs_epu16)(VX(adds_epu16)(onlySharpening ? VX(set1_epi16)(32640) : load(in + k * w + x), more), less);
            store(out + k * w + x, VX(sub_epi16)(VX(adds_epu16)(v, VX(set1_epi16)(255)), VX(set1_epi16)(255)));  // at most code 255, so that the dither has room
        }
    }
    done();
}

// A demosaiced row in 1/16 codes to the output's 1/256 codes, after the adjustments' curves and the saturation/hue matrix.
// lut null: no curve. Colour 0: the curves only, 1: the matrix too, 2: and vibrance (m[9], Q12).
template <int Colour>
static void ROWS(finish)(Row &in, int w, const Lut *lut, const int *m, uint16_t *__restrict o) {  // o: w numbers of blue, then green, then red
    using namespace ROWS(at);
    for (int c = 0; c < 3; c++) {
        uint16_t *v = c == 0 ? in.r : c == 1 ? in.g : in.b, *to = Colour ? v : o + (2 - c) * w;
        if (!lut) {
            for (int x = 0; x < w; x += L) store(to + x, VX(slli_epi16)(load(v + x), 4));
            continue;
        }
        const uint16_t *l = (*lut)[c];
        for (int x = 0; x < w; x += 8) {  // by hand, or the compiler counts after every one
            const uint16_t *f = v + x;
            uint16_t *t = to + x;
            t[0] = l[f[0]], t[1] = l[f[1]], t[2] = l[f[2]], t[3] = l[f[3]], t[4] = l[f[4]], t[5] = l[f[5]], t[6] = l[f[6]], t[7] = l[f[7]];
        }
    }
    if (!Colour) return done();
    const V zero = zeros(), one = VX(set1_epi16)(1), half = VX(set1_epi32)(32768);
    auto two = [](int a, int b) { return VX(set1_epi32)((a & 0xFFFF) | (int)((uint32_t)b << 16)); };
    const V rg[3] = {two(m[0], m[1]), two(m[3], m[4]), two(m[6], m[7])}, b1[3] = {two(m[2], 512), two(m[5], 512), two(m[8], 512)};
    for (int x = 0; x < w; x += L) {
        const V r = VX(srli_epi16)(load(in.r + x), 2), g = VX(srli_epi16)(load(in.g + x), 2), b = VX(srli_epi16)(load(in.b + x), 2);  // so that the products fit
        const V p0 = VX(unpacklo_epi16)(r, g), p1 = VX(unpackhi_epi16)(r, g), q0 = VX(unpacklo_epi16)(b, one), q1 = VX(unpackhi_epi16)(b, one);
        V c[3];
        for (int k = 0; k < 3; k++) c[k] = joinTo65280InLane(VX(srai_epi32)(VX(add_epi32)(VX(madd_epi16)(p0, rg[k]), VX(madd_epi16)(q0, b1[k])), 10), VX(srai_epi32)(VX(add_epi32)(VX(madd_epi16)(p1, rg[k]), VX(madd_epi16)(q1, b1[k])), 10));
        if (Colour == 2) {  // SweetFX's: away from grey, by less the more saturated the colour is (not at all when fully)
            const V R = flip(c[0], set16(-32768)), G = flip(c[1], set16(-32768)), B = flip(c[2], set16(-32768)), M = VX(set1_epi16)((short)m[9]);
            const V left = VX(sub_epi16)(VX(set1_epi16)((short)65280), VX(sub_epi16)(VX(max_epi16)(R, VX(max_epi16)(G, B)), VX(min_epi16)(R, VX(min_epi16)(G, B))));
            const V k = VX(add_epi16)(VX(set1_epi16)(4096), VX(add_epi16)(VX(mulhi_epi16)(M, left), both(VX(srai_epi16)(left, 15), M)));  // left has no sign
            const V a = two(306, 601), z = two(117, 0), round = VX(set1_epi32)(1024 * 32768 + 512);
            const V g0 = VX(srai_epi32)(VX(add_epi32)(VX(add_epi32)(VX(madd_epi16)(VX(unpacklo_epi16)(R, G), a), VX(madd_epi16)(VX(unpacklo_epi16)(B, zero), z)), round), 10);
            const V g1 = VX(srai_epi32)(VX(add_epi32)(VX(add_epi32)(VX(madd_epi16)(VX(unpackhi_epi16)(R, G), a), VX(madd_epi16)(VX(unpackhi_epi16)(B, zero), z)), round), 10);
            const V grey = flip(VX(packs_epi32)(VX(sub_epi32)(g0, half), VX(sub_epi32)(g1, half)), set16(-32768));
            const V kl = VX(mullo_epi16)(grey, k), kh = VX(mulhi_epu16)(grey, k), gk0 = VX(unpacklo_epi16)(kl, kh), gk1 = VX(unpackhi_epi16)(kl, kh);
            for (V &v : c) {
                const V l = VX(mullo_epi16)(v, k), h = VX(mulhi_epu16)(v, k), up = VX(set1_epi32)(2048);
                v = joinTo65280InLane(VX(add_epi32)(g0, VX(srai_epi32)(VX(add_epi32)(VX(sub_epi32)(VX(unpacklo_epi16)(l, h), gk0), up), 12)),
                              VX(add_epi32)(g1, VX(srai_epi32)(VX(add_epi32)(VX(sub_epi32)(VX(unpackhi_epi16)(l, h), gk1), up), 12)));
            }
        }
        for (int k = 0; k < 3; k++) store(o + (2 - k) * w + x, c[k]);
    }
    done();
}

// Every row of a frame comes out a little brighter or darker as a whole: 0.08 of a pixel's noise (measured 23 December, lens
// covered), which is seen as faint moving stripes once the pixels' own noise is averaged away. A row's offset is its mean
// difference to the running average, where that is no more than noise (so what moves counts little), taken off again.
// Offsets are the same amount of light in dark and bright parts; the sensor's gamma curve makes them larger codes in the dark.
void Processor::ROWS(steadyRows)(const uint8_t *bayer, int to) {
    using namespace ROWS(at);
    const int w = w_;
    for (int y = steadied_; y < to; y++) {
        const uint8_t *in = bayer + (size_t)y * w;
        const uint16_t *st = state_.data() + (size_t)y * w;
        short slope[2][8], limit[2][8];  // the gamma curve's, Q4; 8.8
        float noise = 0;
        for (int b = 0; b < 8; b++) {
            slope[0][b] = slope[1][b] = (short)kSlope[b], limit[0][b] = limit[1][b] = (short)((noise_[y & 1][0][b] + noise_[y & 1][1][b]) * 256);  // 2 noise levels, at most 30720
            noise += limit[0][b] / (512.0f * kSlope[b] * 8);  // codes per unit of slope
        }
        const V zero = zeros();
        V sums = zero, norms = zero;  // at most 640 x 54 x 30720
        for (int x = 0; x < w; x += L) {
            const V s = load(st + x), c = VX(slli_epi16)(bytes(in + x), 8);
            const Places b = placesOf(VX(srli_epi16)(s, 13));
            const V l = from(limit, b), k = from(slope, b), up = VX(subs_epu16)(c, s), down = VX(subs_epu16)(s, c);
            const V d = VX(sub_epi16)(VX(sub_epi16)(up, VX(subs_epu16)(up, l)), VX(sub_epi16)(down, VX(subs_epu16)(down, l)));
            sums = VX(add_epi32)(sums, VX(madd_epi16)(d, k)), norms = VX(add_epi32)(norms, VX(madd_epi16)(k, k));
        }
        auto all = [](V v) { int part[H], s = 0; store(part, v); for (int p : part) s += p; return s; };
        const int sum = all(sums), norm = all(norms);
        const float most = 0.25f * noise, off = sum / (norm * 256.0f) * 0.8f, o = (std::min)((std::max)(off, -most), most);
        // The part of a code that is left over is spread over the pixels, else small offsets would be lost,
        // differently in each frame, so that the average has no pattern of it: the lift would show it.
        short take[2][8];
        for (int b = 0; b < 8; b++) take[0][b] = take[1][b] = (short)(int)(o * slope[0][b] * 256);
        uint8_t *out = &steady_[(size_t)y * w];
        const short begin = (short)(y * 89 + frame_ * 97);
        static const short count[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        V spread = VX(add_epi16)(set16(begin), VX(mullo_epi16)(load(count), set16(151)));
        for (int x = 0; x < w; x += L, spread = VX(add_epi16)(spread, set16(L * 151))) {
            const V v = bytes(in + x), t = from(take, placesOf(VX(srli_epi16)(v, 5)));
            V n = VX(adds_epu16)(VX(subs_epu16)(VX(slli_epi16)(v, 8), VX(max_epi16)(t, zero)), VX(max_epi16)(VX(sub_epi16)(zero, t), zero));
            n = VX(sub_epi16)(n, VX(subs_epu16)(n, set16((short)(254 * 256))));
            n = choose(VX(cmpeq_epi16)(v, set16(255)), set16((short)(255 * 256)), n);
            n = VX(srli_epi16)(VX(add_epi16)(n, both(spread, set16(255))), 8);
            store8(out + x, n);
        }
    }
    steadied_ = to;
    done();
}

// Colour noise is what stands out most: white balance makes red or blue two to three times as noisy as green, and each has
// only a quarter of the pixels. The eye sees fine detail in brightness, hardly in colour, so red and blue get their detail
// from the green around them, and only the difference to it is averaged: over the 3 x 3 nearest cells, then over 3 x 3 with
// a gap between, where green is alike (an edge in brightness stops it) and the difference isn't far off (a strongly
// coloured edge does too). No earlier frames are used, so colours can't trail behind what moves.
// In place in filtered_: greens are only read, red and blue only before they are written. Cell row k needs rows to 2k + 8.
void Processor::ROWS(colour)(int ready) {
    using namespace ROWS(at);
    const int cw = w_ / 2, ch = h_ / 2, W = cw + 20;
    enum { C, G, T, D, A };  // difference to green (Q3); green; how alike green and difference must be; difference after the first pass
    auto at = [&](int k, int c, int plane) {  // mirrored past the top and bottom
        k = k < 0 ? -k : k >= ch ? 2 * (ch - 1) - k : k;
        return cell_.data() + (size_t)(((k & 7) * 2 + c) * 5 + plane) * W + 4;
    };
    auto pad = [&](short *p) { p[-1] = p[1], p[-2] = p[2], p[cw] = p[cw - 2], p[cw + 1] = p[cw - 3]; };
    // A neighbour that isn't alike counts as the middle one.
    auto average = [&](int k, int c, int plane, int step, short *o) {
        const short *g = at(k, c, G), *t = at(k, c, T), *l = at(k, c, D), *a = at(k, c, plane);
        const short *p[3] = {at(k - step, c, plane), a, at(k + step, c, plane)}, *q[3] = {at(k - step, c, G), g, at(k + step, c, G)};
        for (int x = 0; x < cw; x += L) {
            const V zero = zeros(), g0 = load(g + x), a0 = load(a + x), tg = load(t + x), tc = load(l + x);
            V sum = zero;
            for (int n = 0; n < 9; n++) {
                if (n == 4) continue;
                const int dx = (n % 3 - 1) * step;
                const V dg = VX(sub_epi16)(load(q[n / 3] + x + dx), g0), da = VX(sub_epi16)(load(p[n / 3] + x + dx), a0);
                const V unlike = either(VX(cmpgt_epi16)(VX(max_epi16)(dg, VX(sub_epi16)(zero, dg)), tg), VX(cmpgt_epi16)(VX(max_epi16)(da, VX(sub_epi16)(zero, da)), tc));
                sum = VX(add_epi16)(sum, without(unlike, da));
            }
            store(o + x, VX(add_epi16)(a0, VX(mulhi_epi16)(VX(add_epi16)(sum, set16(4)), set16(7282))));  // / 9
        }
    };
    short averaged[2][640 / 2];
    for (int k = coloured_ / 2; k < ch && ready >= (std::min)(2 * k + 9, h_); k++) {
        for (; cells_ <= (std::min)(k + 3, ch - 1); cells_++) {
            const int y = 2 * cells_, w = w_;
            const uint16_t *e = filtered_.data() + (size_t)y * w, *o = e + w, *u = y ? e - w : o, *d = y + 2 < h_ ? o + w : e;  // even row G R, odd row B G
            for (int c = 0; c < 2; c++) {
                short *p = at(cells_, c, C), *g = at(cells_, c, G), *t = at(cells_, c, T);
                short *l = at(cells_, c, D);
                auto even = [](const uint16_t *v) { return both(load(v), set32(0xFFFF)); };  // v[0], v[2], v[4], v[6]
                auto odd = [](const uint16_t *v) { return VX(srli_epi32)(load(v), 16); };
                auto cell = [&](int s, int own, int x) { g[x] = (short)((s + 512) >> 10), p[x] = (short)((own * 4 - s + 64) >> 7); };
                for (int x = 0; x < cw; x += L) {
                    V green[2], rest[2];
                    for (int k = 0; k < 2; k++) {
                        const int i = 2 * x + L * k;
                        const V s = c == 0 ? VX(add_epi32)(VX(add_epi32)(even(e + i), even(e + i + 2)), VX(add_epi32)(odd(u + i), odd(o + i)))
                                                 : VX(add_epi32)(VX(add_epi32)(odd(o + i), odd(o + i - 2)), VX(add_epi32)(even(e + i), even(d + i)));
                        green[k] = VX(srai_epi32)(VX(add_epi32)(s, set32(512)), 10);
                        rest[k] = VX(srai_epi32)(VX(add_epi32)(VX(sub_epi32)(VX(slli_epi32)(c == 0 ? odd(e + i) : even(o + i), 2), s), set32(64)), 7);
                    }
                    store(g + x, join(green[0], green[1])), store(p + x, join(rest[0], rest[1]));
                }
                if (c == 0) cell(2 * e[w - 2] + u[w - 1] + o[w - 1], e[w - 1], cw - 1); else cell(2 * o[1] + e[0] + d[0], o[0], 0);  // the picture's edge
                for (int x = 0; x < cw; x++) t[x] = alikeG_[g[x]], l[x] = alikeC_[c][g[x]];
                pad(p), pad(g);
            }
        }
        for (int n = k ? k + 2 : 0; n <= k + 2 && n < ch; n++)
            for (int c = 0; c < 2; c++) average(n, c, C, 1, at(n, c, A)), pad(at(n, c, A));
        for (int c = 0; c < 2; c++) {
            average(k, c, A, 2, averaged[c]);
            uint16_t *v = filtered_.data() + (size_t)(2 * k + c) * w_;
            const uint16_t *age = age_.data() + (size_t)(2 * k + c) * w_;
            const short *was = at(k, c, C), *a = averaged[c];
            const V own = set32(c == 0 ? (int)0xFFFF0000 : 0xFFFF);
            for (int x = 0; x < cw; x += L) {
                const V more = VX(sub_epi16)(load(a + x), load(was + x)), v0 = load(v + 2 * x), v1 = load(v + 2 * x + L);
                // The average over time takes colour noise out too, and no detail: from 16 frames on, this does less the older it is.
                auto part = [&](const uint16_t *g) {  // Q11
                    const V a = c == 0 ? VX(srli_epi32)(load(g), 16) : both(load(g), set32(0xFFFF));
                    return VX(cvtps_epi32)(VX(min_ps)(VX(div_ps)(setf(16 * 8 * 2048), VX(max_ps)(number(a), setf(1))), setf(2048)));
                };
                auto add = [&](V m, V r, V f) { return VX(add_epi32)(VX(srai_epi32)(VX(madd_epi16)(m, f), 6), c == 0 ? VX(srli_epi32)(r, 16) : both(r, set32(0xFFFF))); };
                const V n = joinTo65280(add(lowerSigned(more), v0, part(age + 2 * x)), add(upperSigned(more), v1, part(age + 2 * x + L)));
                auto put = [&](V n, V v) { return choose(own, c == 0 ? VX(slli_epi32)(n, 16) : n, v); };
                store(v + 2 * x, put(lower(n), v0)), store(v + 2 * x + L, put(upper(n), v1));
            }
        }
        coloured_ = 2 * k + 2;
    }
    done();
}

// Local tone mapping: one curve for the whole picture can only show a window's detail by taking it from the rest. The picture's base (what is
// left without detail, but with its strong edges, so that there are no halos: He's guided filter) is squeezed where it is bright, all
// colours of a cell alike, so a blue sky stays blue, and the detail on it is kept, a little stronger. With nothing over white it does nothing.
// shortcut: the base is the last frames', so what moves fast is a few frames late in it
void Processor::ROWS(even)(int16_t *upper, int16_t *lower, int y) {
    using namespace ROWS(at);
    const int size = w_ / 80, shift = size == 8 ? 3 : 2, rows = (int)logs_.size() / 80, cells = w_ / 2, at = (std::min)(y / size, rows - 1);
    float *sum = logs_.data() + (size_t)at * 80, *sq = squares_.data() + (size_t)at * 80;
    alignas(32) float by[320], add[320];  // the base's line, between the blocks' centres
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
        for (int x = 0; x < cells; x++) {
            const int i = between_[x].i;
            const float f = between_[x].f;
            by[x] = line[0][i] + (line[0][i + 1] - line[0][i]) * f, add[x] = line[1][i] + (line[1][i + 1] - line[1][i]) * f;
        }
    }
    const V ones = set16(1), low = set32(0x7fffff), one = set32(0x3f800000);
    const F from = setf(log2f(kEvenFrom)), less = setf(squeeze_ - 1), more = setf(0.35f * (1 - squeeze_)), zero = VX(setzero_ps)(), unit = setf(1);
    alignas(32) float each[H];
    for (int x = 0; x < cells; x += H) {
        V a = load(upper + 2 * x), b = load(lower + 2 * x);
        const F light = VX(max_ps)(VX(mul_ps)(number(VX(add_epi32)(VX(madd_epi16)(a, ones), VX(madd_epi16)(b, ones))), setf(0.25f)), setf(16));
        const V bits = toBits(light);
        const F m = fromBits(either(both(bits, low), one));  // log2 to 0.01: the exponent, and a parabola for the rest
        const F l = VX(add_ps)(number(VX(sub_epi32)(VX(srli_epi32)(bits, 23), set32(127))), VX(sub_ps)(VX(mul_ps)(m, VX(sub_ps)(setf(2), VX(mul_ps)(m, setf(1 / 3.0f)))), setf(5 / 3.0f)));
        VX(store_ps)(each, l);
        for (int i = 0; i < H; i++) { const int j = 2 * (x + i) >> shift; sum[j] += each[i], sq[j] += each[i] * each[i]; }
        if (!on) continue;
        const F base = VX(add_ps)(VX(mul_ps)(VX(load_ps)(by + x), l), VX(load_ps)(add + x)), over = VX(max_ps)(VX(sub_ps)(base, from), zero);
        if (!VX(movemask_ps)(VX(sub_ps)(zero, over))) continue;
        const F d = VX(max_ps)(VX(min_ps)(VX(add_ps)(VX(mul_ps)(over, less), VX(mul_ps)(VX(mul_ps)(VX(min_ps)(over, unit), more), VX(sub_ps)(l, base))), unit), setf(-4));
        const F up = VX(add_ps)(d, setf(8));  // 2 to the power of d
        const V whole = VX(cvttps_epi32)(up);
        const F f = VX(sub_ps)(up, number(whole));
        const F gain = VX(mul_ps)(fromBits(VX(slli_epi32)(VX(add_epi32)(whole, set32(127 - 8)), 23)), VX(add_ps)(unit, VX(mul_ps)(f, VX(add_ps)(setf(0.6565f), VX(mul_ps)(f, setf(0.3435f))))));
        const F g0 = twiceLow(gain), g1 = twiceHigh(gain);
        for (int16_t *row : {upper + 2 * x, lower + 2 * x}) {
            const V v = load(row);
            store(row, join(VX(cvtps_epi32)(VX(mul_ps)(number(lowerSigned(v)), g0)), VX(cvtps_epi32)(VX(mul_ps)(number(upperSigned(v)), g1))));
        }
    }
    done();
}

void Processor::ROWS(merge)(const uint8_t *bayer, int from, int to) {
    using namespace ROWS(at);
    const int w = w_, k = turn_ == Camera::kShort;
    Seen &now = seen_[k];
    const Seen &other = seen_[!k], &lng = seen_[0];
    const float ls = seen_[1].counts, ll = lng.counts;
    const F share = setf(pairs_ ? (k ? ll : ls) / (ll + ls) : 0), one = setf(1), zero = VX(setzero_ps)();
    const F full = setf(lng.full), slope = setf(1.0f / (std::max)(lng.full - lng.fade, 1));
    const V ones = set16(1), blown = set16((short)(here_[0][254] - 1)), dim = set16((short)(here_[0][254] * (early_ ? 0.1f : 0.25f)));
    const int turn = frame_ * 39 & 63;
    alignas(32) int16_t mix[2][640];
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
                if (!learn && !(x & 31) && !bright(upper + x, lower + x)) { x += 30; continue; }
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
            for (int x = 0; x < w; x += L) {
                const V d0 = VX(subs_epi16)(load(p[0] + x), load(c[0] + x)), d1 = VX(subs_epi16)(load(p[1] + x), load(c[1] + x));
                VX(storeu_ps)(apart + 1 + x / 2, VX(mul_ps)(number(VX(add_epi32)(VX(madd_epi16)(d0, ones), VX(madd_epi16)(d1, ones))), setf(0.25f)));
            }
            apart[0] = apart[1], apart[w / 2 + 1] = apart[w / 2];
        }
        if (pairs_) for (int x = 0; x < w; x += L) {
            const V c0 = load(c[0] + x), c1 = load(c[1] + x), p0 = load(p[0] + x), p1 = load(p[1] + x), l0 = k ? p0 : c0, l1 = k ? p1 : c1;
            V m = VX(max_epi16)(l0, l1);
            m = VX(srai_epi32)(VX(slli_epi32)(VX(max_epi16)(m, VX(srli_epi32)(m, 16)), 16), 16);
            const F fits = VX(min_ps)(VX(max_ps)(VX(mul_ps)(VX(sub_ps)(full, number(m)), slope), zero), one);  // 0: blown out in the long one
            const V d0 = VX(subs_epi16)(p0, c0), d1 = VX(subs_epi16)(p1, c1);
            // With a neighbour on either side, or a lone cell's noise passes for something that moved (28 December: dark specks).
            const float *of = apart + 1 + x / 2;
            const F mid = VX(loadu_ps)(of), d = VX(mul_ps)(VX(add_ps)(VX(add_ps)(mid, mid), VX(add_ps)(VX(loadu_ps)(of - 1), VX(loadu_ps)(of + 1))), setf(0.25f));
            const F off = VX(max_ps)(d, VX(sub_ps)(zero, d));
            alignas(32) int at[H];
            store(at, VX(srai_epi32)(VX(add_epi32)(VX(madd_epi16)(l0, ones), VX(madd_epi16)(l1, ones)), 8));
            for (int &a : at) a = (std::min)((std::max)(a, 0), kLevels - 1);
            const F alike = VX(min_ps)(VX(max_ps)(VX(sub_ps)(setf(2), VX(mul_ps)(off, pickFloats(per_, at))), zero), one);
            const F a = VX(mul_ps)(alike, share), part = k ? VX(mul_ps)(a, fits) : VX(sub_ps)(one, VX(mul_ps)(fits, VX(sub_ps)(one, a)));
            V by = VX(cvtps_epi32)(VX(mul_ps)(part, setf(32767)));
            by = either(by, VX(slli_epi32)(by, 16));
            auto put = [&](V cur, V was, V diff, int16_t *to16) {
                // Blown out, and it wasn't nearly as bright in the last short one: something bright came in, at least as bright as that. Else
                // the short one is right: at 120 fps the sensor goes from code 180 straight to 255 (28 December), and that would flicker.
                if (!k) {
                    const V most = both(VX(cmpgt_epi16)(cur, blown), VX(cmpgt_epi16)(dim, was));
                    diff = choose(most, VX(subs_epi16)(VX(max_epi16)(was, cur), cur), diff);
                }
                store(to16, VX(add_epi16)(cur, VX(add_epi16)(VX(slli_epi16)(VX(mulhi_epi16)(diff, by), 1), VX(srli_epi16)(VX(mullo_epi16)(diff, by), 15))));
            };
            put(c0, p0, d0, mix[0] + x), put(c1, p1, d1, mix[1] + x);
            if (learn) {
                alignas(32) float o[H], f[H];
                VX(store_ps)(o, off), VX(store_ps)(f, fits);
                for (int i = 0; i < H; i++) if (float &q = quiet_[at[i]]; f[i] == 1) q = (std::max)(q * (o[i] < q ? 1 - 3 / 512.0f : 1 + 1 / 512.0f), 1.0f);
                for (int i = 0; i < H; i++) if (at[i] < 3) {
                    darks_++;
                    for (int r = 0; r < 2; r++) for (int j = 0; j < 2; j++) { const int v = l_(r)[x + i * 2 + j] - s_(r)[x + i * 2 + j]; darker_[r][j] += (std::min)((std::max)(v, -most), most); }
                }
            }
        }
        if (!pairs_) for (int r = 0; r < 2; r++) memcpy(mix[r], c[r], w * sizeof *c[r]);
        ROWS(even)(mix[0], mix[1], y);
        const int top = (int)tone_.size() - 1 - kLightBlack;  // even() can make a small lamp brighter than the curve goes
        for (int r = 0; r < 2; r++) {
            const uint8_t *noise = kBlueNoise[(y + r + frame_ * 27) & 63];
            uint8_t turned[64];
            memcpy(turned, noise + turn, 64 - turn), memcpy(turned + 64 - turn, noise, turn);
            const int16_t *in = mix[r];
            uint8_t *out = both_.data() + (size_t)(y + r) * w;
            for (int x = 0; x < w; x += L) {
                alignas(32) uint16_t i[L], dither[L];
                store(i, VX(add_epi16)(VX(min_epi16)(VX(max_epi16)(load(in + x), set16(-kLightBlack)), set16(top)), set16(kLightBlack)));
                for (int k = 0; k < L; k += 4) {
                    const uint64_t four = tone_[i[k]] | (uint64_t)tone_[i[k + 1]] << 16 | (uint64_t)tone_[i[k + 2]] << 32 | (uint64_t)tone_[i[k + 3]] << 48;
                    memcpy(dither + k, &four, 8);
                }
                store8(out + x, VX(srli_epi16)(VX(add_epi16)(load(dither), bytes(turned + x % 64)), 8));
            }
        }
    }
    done();
}

// Two rows of the output, oy and the next, in brightness and colour; l: what line() gives, of both.
void Processor::ROWS(yuv)(const uint16_t *l, int oy) {
    using namespace ROWS(at);
    const int w = w_, rows = h_ - 2 * cut_, to = oy - cut_, left = side_, right = w - side_, cols = right - left, *m = t_.yuv;
    const V zero = zeros();
    auto two = [](int a, int b) { return set32((a & 0xFFFF) | (int)((uint32_t)b << 16)); };
    auto half = [&](const uint16_t *l, int c, int x) { return flip(load(l + (2 - c) * w + x), set16(-32768)); };  // colour c (red, green, blue) less 32768
    const V yrg = two(m[0], m[1]), yb = two(m[2], 0), yround = set32(32768 * (m[0] + m[1] + m[2]) + 2048), from = set16(4096);
    auto Y = [&](const uint16_t *l, int x, const uint8_t *noise) {  // L numbers of 0 to 255
        const V r = half(l, 0, x), g = half(l, 1, x), b = half(l, 2, x);
        const V lo = VX(add_epi32)(VX(add_epi32)(VX(madd_epi16)(VX(unpacklo_epi16)(r, g), yrg), VX(madd_epi16)(VX(unpacklo_epi16)(b, zero), yb)), yround);
        const V hi = VX(add_epi32)(VX(add_epi32)(VX(madd_epi16)(VX(unpackhi_epi16)(r, g), yrg), VX(madd_epi16)(VX(unpackhi_epi16)(b, zero), yb)), yround);
        return VX(srli_epi16)(VX(add_epi16)(VX(add_epi16)(joinTo65280InLane(VX(srai_epi32)(lo, 12), VX(srai_epi32)(hi, 12)), from), bytes(noise + (x & 63))), 8);
    };
    // u and v, in turn, of H pairs of pixels in each of `n` rows. The factors add up to 0, so the 32768 cancel out.
    auto UV = [&](const uint16_t *l, int n, int x, const uint8_t *noise) {
        const V d = lower(bytes(noise + (x / 2 & 63)));
        V c[2];
        for (int k = 0; k < 2; k++) {
            V sum = zero;
            for (int i = 0; i < n * 3; i++) sum = VX(add_epi32)(sum, VX(madd_epi16)(half(l + i / 3 * 3 * w, i % 3, x), set16(m[3 + k * 3 + i % 3])));
            sum = n == 1 ? VX(srai_epi32)(VX(add_epi32)(sum, set32(4096)), 13) : VX(srai_epi32)(VX(add_epi32)(sum, set32(8192)), 14);
            c[k] = VX(srli_epi32)(VX(add_epi32)(VX(add_epi32)(sum, set32(32768)), k ? VX(sub_epi32)(set32(255), d) : d), 8);
        }
        return either(c[0], VX(slli_epi32)(c[1], 16));
    };
    if (f_ == Format::YUY2) for (int k = 0; k < 2; k++) {
        uint8_t *o = out_ + (size_t)(to + k) * cols * 2;
        const uint8_t *noise = kBlueNoise[(oy + k) & 63];
        for (int x = left; x < right; x += L) store(o + 2 * (x - left), either(Y(l + k * 3 * w, x, noise), VX(slli_epi16)(UV(l + k * 3 * w, 1, x, noise), 8)));
    } else {  // brightness first; then u and v at half size, in turn (NV12) or one after the other (I420)
        uint8_t *y0 = out_ + (size_t)to * cols, *uv = out_ + (size_t)cols * rows + (size_t)(to / 2) * cols;
        uint8_t *up = out_ + (size_t)cols * rows + (size_t)(to / 2) * (cols / 2), *vp = up + (size_t)(cols / 2) * (rows / 2);
        for (int x = left; x < right; x += L) {
            store8(y0 + x - left, Y(l, x, kBlueNoise[oy & 63])), store8(y0 + cols + x - left, Y(l + 3 * w, x, kBlueNoise[(oy + 1) & 63]));
            const V c = UV(l, 2, x, kBlueNoise[(oy / 2 + 32) & 63]);
            if (f_ == Format::NV12) { store8(uv + x - left, c); continue; }
            uint8_t apart[L];
            store8(apart, join(VX(srli_epi32)(VX(slli_epi32)(c, 16), 16), VX(srli_epi32)(c, 16)));
            memcpy(up + (x - left) / 2, apart, H), memcpy(vp + (x - left) / 2, apart + H, H);
        }
    }
    done();
}

#undef VX
