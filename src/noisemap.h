// How much each pixel of the camera changes from frame to frame, for the settings app's views of the noise.
#pragma once
#include <math.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "ps3eye.h"

namespace ps3eye {

inline float middle(std::vector<float> &v) {  // the median: a lamp or a screen in the picture doesn't move it
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}
struct Bias {  // the mean of many, and how much each pixel changes
    std::vector<int> sum;  // Q6
    std::vector<float> change;  // the squared changes from frame to frame, summed (Q12): slow drift hardly counts
    std::vector<uint8_t> last;
    int n = 0, most = 1024;
    void add(const uint8_t *raw, size_t size) {
        if (sum.size() != size) sum.assign(size, 0), change.assign(size, 0), n = 0;
        if (n >= most) {  // newer frames count more from here on, so slow changes show
            for (size_t i = 0; i < size; i++) sum[i] /= 2, change[i] /= 2;
            n /= 2;
        }
        for (size_t i = 0; i < size; i++) {
            const int v = Camera::linear(raw[i]);
            sum[i] += v;
            if (n) { const float d = (float)(v - Camera::linear(last[i])); change[i] += d * d; }
        }
        last.assign(raw, raw + size), n++;
    }
    std::vector<float> varies() const {  // each pixel's standard deviation, in codes of 255 (linear light)
        std::vector<float> sd(change.size());
        for (size_t i = 0; i < sd.size(); i++) sd[i] = sqrtf(change[i] / (2 * (std::max)(n - 1, 1))) / 64;
        return sd;
    }
    double noise() const { auto sd = varies(); return middle(sd); }  // the usual pixel's
};

// How much each pixel varies, as its standard deviation, against what is usual for its colour and brightness: white balance amplifies
// one colour's noise more than another's, and light itself arrives unevenly, by the root of how much there is, which would show the
// scene. `usual`: of red, green and blue at any brightness, in codes of 255. Black: always the same; dark grey: as usual; white: 2.5
// times that or more. What is left of the scene is what moves, and pixels that are too bright, which don't vary.
inline void drawVariation(const Bias &b, int w, std::vector<uint8_t> &bgr, float usual[3]) {
    const std::vector<float> sd = b.varies();
    const size_t n = sd.size();
    auto colour = [&](size_t i) { const size_t x = i % w & 1, y = i / w & 1; return x == y ? 1 : x ? 0 : 2; };  // G R / B G
    bgr.resize(n * 3);
    std::vector<std::pair<int, uint32_t>> by;  // brightness and pixel
    std::vector<float> some;
    for (int c = 0; c < 3; c++) {
        by.clear(), some.clear();
        for (size_t i = 0; i < n; i++) if (colour(i) == c) by.push_back({b.sum[i], (uint32_t)i}), some.push_back(sd[i]);
        usual[c] = (std::max)(middle(some), 0.01f);
        std::sort(by.begin(), by.end());
        const size_t kSteps = 32, each = by.size() / kSteps;  // as many pixels in each step of brightness
        std::vector<float> at, level;
        for (size_t s = 0; s < kSteps; s++) {
            some.clear();
            for (size_t k = s * each; k < (s + 1) * each; k++) some.push_back(sd[by[k].second]);
            level.push_back((float)by[s * each + each / 2].first), at.push_back((std::max)(middle(some), 0.01f));
        }
        size_t s = 0;
        for (const auto &p : by) {
            while (s + 2 < kSteps && level[s + 1] < p.first) s++;
            const float t = level[s + 1] > level[s] ? (std::min)((std::max)((p.first - level[s]) / (level[s + 1] - level[s]), 0.f), 1.f) : 0;
            memset(&bgr[(size_t)p.second * 3], (int)(std::min)(255.0f, sd[p.second] * 100 / (at[s] + t * (at[s + 1] - at[s]))), 3);
        }
    }
}

} // namespace ps3eye
