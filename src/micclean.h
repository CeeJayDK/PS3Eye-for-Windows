// Live clean-up of the PS3 Eye's four microphones: voice filter, noise suppression, and combining them for the
// voice's own direction.
// Used by the microphone effect (micapo.cpp) and checked against the offline prototype in tools/micdsp.
// process() allocates nothing, takes no locks and does not touch the disk or registry: it runs on Windows' audio thread.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <complex>
#include "settings.h"
extern "C" {
#include "../third_party/rnnoise-0.2/include/rnnoise.h"
}

namespace ps3eye {

// The video's whine. While the camera films, its USB chip stores the picture in blocks of 32 rows, and the microphones pick that up:
// tones at every multiple of the frame rate, the 16th the loudest (960 Hz at 60 fps). Picture and sound run from the same crystal, so
// a frame is a known number of samples (266.56 at 60 fps, right to 0.2 ppm), and the sound that repeats with it can be learnt and
// taken away. The effect doesn't know the video mode, so it looks for the modes' own tones.
class Whine {
public:
    void step(double *x, int ch) {
        double m = 0;
        for (int c = 0; c < ch; c++) m += x[c];
        for (Tone &t : tones_) for (Part &q : t.part) q.sum += m * q.at, q.at *= q.turn;
        if (++n_ == kBlock) look();
        if (!found_) return;
        const int a = (int)pos_, b = a + 1 < size_ ? a + 1 : 0;
        const double f = pos_ - a, k = calm_ ? 2 * std::max(kLearn * period_, 1 / (2 + seen_)) : 0;
        for (int c = 0; c < ch; c++) {
            x[c] -= wave_[a][c] * (1 - f) + wave_[b][c] * f;
            const double e = k * std::max(-most_, std::min(most_, x[c]));
            wave_[a][c] += (1 - f) * e, wave_[b][c] += f * e;
        }
        if (calm_) seen_ += 1 / period_;
        if ((pos_ += size_ / period_) >= size_) pos_ -= size_;
    }
    // Whether the last 20 ms were background only, and how loud that is: nothing is learnt from a voice, or its echo would stay.
    void calm(bool yes, double level) { calm_ = yes, loud_ += !yes, most_ = 4 * level; }
    double period() const { return found_ ? period_ : 0; }  // samples a frame, 0: no video heard
    // Samples a frame as the driver says it, so there is nothing to wait for; 0: it says nothing, so listen.
    void tell(double period) {
        told_ = period >= 32 && period <= kSize / 2 ? period : 0;
        if (told_) start(told_);
        else found_ = false;
    }

private:
    typedef std::complex<double> cd;
    static constexpr int kBlock = 16000, kBlocks = 8;  // a tone counts when its phase holds over 8 calm seconds
    static constexpr int kSize = 2136;                 // two steps a sample for the longest frame (15 fps)
    static constexpr double kLearn = 1.0 / (16000 * 6);  // over 6 s
    struct Part { cd turn, at = 1, sum, last[kBlocks]; };  // one multiple of the frame rate
    struct Tone {
        double period;  // samples a frame
        Part part[2];
        Tone(double p, int k, int l) : period(p) { part[0].turn = std::polar(1.0, -2 * 3.14159265358979323846 * k / p), part[1].turn = std::polar(1.0, -2 * 3.14159265358979323846 * l / p); }
    };
    void start(double period) { found_ = true, period_ = period, size_ = (int)ceil(2 * period_), pos_ = seen_ = 0, memset(wave_, 0, sizeof wave_); }
    void look() {
        n_ = 0;
        const bool use = loud_ < 10;  // of 50
        loud_ = 0;
        const Tone *best = nullptr;
        for (Tone &t : tones_) {
            double held = kBlocks;
            for (Part &q : t.part) {
                if (use) q.last[blocks_ % kBlocks] = q.sum / (std::abs(q.sum) + 1e-30);
                q.sum = 0, q.at /= std::abs(q.at);
                cd s;
                for (const cd &u : q.last) s += u;
                held = std::min(held, std::abs(s));
            }
            // Half the frame rate has the same tones, so the longest frame that fits is right for both.
            if (held > (found_ && period_ == t.period ? 0.7 : 0.92) * kBlocks && (!best || t.period > best->period)) best = &t;
        }
        blocks_ += use;
        if (told_) return;
        if (best && found_ && best->period == period_) return;
        found_ = false;
        if (best) start(best->period);
    }
    // Clocks of the 24 MHz crystal: 1500 a sample; 784 a row and 510 rows a frame at 640 x 480 and 60 fps, 576 and 278 at 320 x 240 and 150 fps.
    static constexpr double vga(double fps) { return 784.0 * 510 / 1500 * 60 / fps; }
    static constexpr double qvga(double fps) { return 576.0 * 278 / 1500 * 150 / fps; }
    // Two multiples for each mode, which must both be there: with one, another mode's tones were often taken for it (11 of 30 modes
    // wrong or not found; measured in all of them, 31 December). They are loud there and never both in a mode with other frames.
    // shortcut: 17 fps and less at 320 x 240, and 10 and less at 640 x 480, aren't recognized; only our own preview offers those.
    Tone tones_[28] = {{vga(120), 4, 7}, {vga(100), 4, 6}, {vga(90), 4, 9}, {vga(75), 7, 80}, {vga(60), 16, 80}, {vga(50), 16, 80}, {vga(40), 16, 80},
                       {vga(100 / 3.0), 16, 80}, {vga(30), 16, 80}, {vga(25), 16, 80}, {vga(20), 16, 80}, {vga(15), 16, 80},
                       {qvga(375), 2, 3}, {qvga(300), 3, 4}, {qvga(250), 3, 4}, {qvga(225), 3, 4}, {qvga(187.5), 3, 22}, {qvga(150), 22, 44},
                       {qvga(140.625), 22, 44}, {qvga(125), 22, 44}, {qvga(100), 22, 44}, {qvga(93.75), 22, 44}, {qvga(75), 22, 44}, {qvga(60), 22, 44},
                       {qvga(50), 43, 44}, {qvga(187.5 * 6 / 28), 22, 44}, {qvga(37.5), 22, 44}, {qvga(30), 22, 44}};
    int n_ = 0, loud_ = 0, size_ = 1;
    unsigned blocks_ = 0;
    bool calm_ = false, found_ = false;
    double told_ = 0, most_ = 0, period_ = 1, pos_ = 0, seen_ = 0, wave_[kSize][4] = {};
};

class MicClean {
public:
    static constexpr int kRate = 16000, kMaxCh = 4;
    static constexpr int H = 160;                       // all noise suppression works on 10 ms at a time, as Windows' sound engine does
    static constexpr int N = 512, V = 160, B = N / 2 + 1;  // our own looks at 32 ms, and one 10 ms fades into the next over V samples
    static constexpr int kSide = 8;                        // half a millisecond, to put the microphones in step (steps())
    static constexpr int kNetDelay = 352;                  // RNNoise's (neural())
    // Samples from in to out. steady: process() always gets whole blocks of H; else it must always have H - 1 samples ready.
    static constexpr int delayOf(int noise, bool steady) { return !noise ? kSide : (noise == kMicNoiseNeural ? kSide + kNetDelay : V) + (steady ? 0 : H - 1); }

    MicClean() {
        const double pi = 3.14159265358979;
        // Uneven windows: looking back far tells close pitches apart, but only what comes after a sound makes it wait. In: a slow rise
        // and a fall over the last V. Out: only the last H + V, so that both together fade one frame into the next.
        for (int i = 0; i < N; i++) win_[i] = i < N - V ? sin(pi / 2 * (i + 0.5) / (N - V)) : cos(pi / 2 * (i - N + V + 0.5) / V);
        for (int i = 0; i < H + V; i++) {
            const double t = i < V ? sin(pi / 2 * (i + 0.5) / V) : i < H ? 1 : cos(pi / 2 * (i - H + 0.5) / V);
            back_[i] = t * t / win_[N - H - V + i];
        }
        for (int i = 0; i < N / 2; i++) tw_[i] = std::polar(1.0, -2 * pi * i / N);
        double sum = 0;
        for (int i = 0; i <= 2 * kTaps; i++) {  // low-pass at 7.9 kHz, Blackman window
            const double t = i - kTaps, x = 2 * 7900.0 / 48000 * t;
            sum += fir_[i] = (float)((t ? sin(pi * x) / (pi * x) : 1) * (0.42 + 0.5 * cos(pi * t / kTaps) + 0.08 * cos(2 * pi * t / kTaps)));
        }
        for (float &v : fir_) v = (float)(v / sum);
        reset(kMaxCh);
    }
    ~MicClean() { rnnoise_destroy(net_); }
    MicClean(const MicClean &) = delete;
    MicClean &operator=(const MicClean &) = delete;
    void set(const Settings &s) {  // from any thread; process() picks it up
        want_ = (uint32_t)(s.micClean | s.micNoise << 1 | s.micVoice << 3 | s.micCutoff << 4 | s.micStrength << 13);
    }
    // Gives what Less noise takes away instead of what it leaves, to listen to (the sound test): the two add up to the sound before it.
    // Not the rumble of the voice filter or the video's whine. From any thread.
    void giveRemoved(bool on) { removed_ = on; }
    // Noise suppression by strength 0-100: how far (dB) noise is lowered at most, and the factor on the measured noise.
    // 25 and 50 (15 and 25 dB) were compared by ear.
    static double floorDb(int strength) { return 5 + 0.4 * strength; }
    static double over(int strength) { return (4 + strength * strength / 1250.0) / 6; }
    void reset(int channels, bool steady = false) {  // not while process() runs; steady: see delayOf()
        ch_ = channels, steady_ = steady;
        cfg_ = kNone;
        for (int c = 0; c < kMaxCh; c++) floor_[c] = Floor(), w_[c] = 1.0 / ch_;
        floorN_ = windows_ = 0, ref_ = 0;
        whine_ = Whine(), video_ = 0;
    }
    void video(double period) { tell_ = period; }  // see Whine::tell; from any thread
    double videoPeriod() const { return whine_.period(); }  // samples a video frame while its whine is taken away, else 0
    int delay() const { const uint32_t w = want_; return w & 1 ? delayOf(w >> 1 & 3, steady_) : 0; }

    // Interleaved samples; in and out may be the same buffer. Every output channel gets the same cleaned sound, so
    // apps that use one, two or all channels all get it. Switched off, the four microphones pass unchanged.
    void process(const float *in, float *out, int frames) {
        const uint32_t want = want_;
        if (want != cfg_) apply(want);
        if (const double p = tell_; p != video_) video_ = p, whine_.tell(p);
        if (!(cfg_ & 1)) {
            if (removed_) std::fill(out, out + (size_t)frames * ch_, 0.f);  // nothing
            else if (in != out) memcpy(out, in, sizeof(float) * frames * ch_);
            return;
        }
        for (int n; frames > 0; frames -= n, in += (size_t)n * ch_, out += (size_t)n * ch_) {
            n = std::min(frames, H);
            for (int i = 0; i < n; i++) take(in + (size_t)i * ch_);
            // More asked for than is ready: silence first, and from then on that much later.
            const int none = std::max(0, n - ready_);
            for (int i = 0; i < n; i++)
                for (int c = 0; c < ch_; c++) out[(size_t)i * ch_ + c] = i < none ? 0 : (float)out_[i - none];
            ready_ -= n - none;
            memmove(out_, out_ + n - none, sizeof(double) * ready_);
        }
    }

private:
    typedef std::complex<double> cd;
    static constexpr uint32_t kNone = 0xFFFFFFFF;
    static constexpr int kNet = H, kTaps = 48, kHist = 2 * kTaps / 3;
    static constexpr int kRoom = 3 * H;  // samples ready at most: H - 1 ahead, and up to H for each of two frames
    static constexpr double kDrift = 0.0008, kKeep = 0.98;  // how fast the noise may change; how much of the frame before counts
    static constexpr int kWindow = kRate / 50;  // 20 ms: one step of the noise floor measurement

    bool own() const { return !noise_ || noise_ == kMicNoiseNeural; }  // puts them in step by steps(); hop() does it for every frequency

    void give(double y) { if (ready_ < kRoom) out_[ready_++] = y; }

    void take(const float *in) {  // one sample of every microphone
        double x[kMaxCh], a = 0;
        bool sound = false;
        for (int c = 0; c < ch_; c++) {
            x[c] = fabsf(in[c]) < 8 ? in[c] : 0;  // also turns NaN into 0, which would stay in the filters for good
            sound |= x[c] != 0;
            if (voice_) x[c] = hp_[c][1].step(q_[1], hp_[c][0].step(q_[0], x[c]));
            floor_[c].energy += x[c] * x[c];
        }
        whine_.step(x, ch_);
        for (int c = 0; c < ch_ && own(); c++) {
            const double *now = line_[c] + 2 * kSide + floorN_;
            line_[c][2 * kSide + floorN_] = x[c];
            double y = 0;
            for (int t = 0; t <= 2 * kSide; t++) y += step_[c][t] * now[-t];
            a += w_[c] * y;
        }
        started_ |= sound;  // digital silence before the microphone delivers is not its noise
        if (++floorN_ == kWindow) weigh();
        if (!noise_) { give(removed_ ? 0 : a); return; }
        if (!waited_ && started_) runs_ = true;  // only from the start of a block, so that blocks stay whole
        if (++waited_ == H) waited_ = 0;
        if (!runs_) give(0);
        else if (noise_ == kMicNoiseNeural) {
            up_[kHist + fill_] = (float)a;
            if (++fill_ == H) neural();
        } else {
            for (int c = 0; c < ch_; c++) in_[c][N - H + fill_] = x[c];
            if (++fill_ == H) hop();
        }
    }

    struct Coef { double b0, b1, a1, a2; };  // b2 = b0
    struct Biquad {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        double step(const Coef &q, double x) {
            double y = q.b0 * (x + x2) + q.b1 * x1 - q.a1 * y1 - q.a2 * y2;
            x2 = x1, x1 = x, y2 = y1, y1 = y;
            return y;
        }
    };
    struct Bands {  // noise suppression state of one signal
        double S[B], noise[B], curMin[B], mins[4][B], Pprev[B], Gprev[B];
        double unsure[B];  // the noise estimate's relative variance (Kalman): the surer, the less a new frame counts
        double mean[B], square[B];  // of the power against the noise, over the last ~0.2 s
        double voice[B];  // smoothed excess over the noise
        int held[B];      // frames a tone has been held
        int frame;
    };
    struct Floor { double energy = 0, S = 0, cur = 1e9, mins[8] = {1e9, 1e9, 1e9, 1e9, 1e9, 1e9, 1e9, 1e9}; };

    void apply(uint32_t cfg) {
        const bool modeOnly = cfg_ != kNone && (cfg & 7) == (cfg_ & 7);  // only the voice filter or the strength changed
        cfg_ = cfg;
        noise_ = cfg >> 1 & 3;
        if (noise_ == kMicNoiseNeural && !net_) noise_ = kMicNoiseMix;  // no memory for it
        voice_ = (cfg >> 3 & 1) != 0;
        gmin_ = pow(10, -floorDb(cfg >> 13) / 20), over_ = over(cfg >> 13);
        const double k = tan(3.14159265358979 * (cfg >> 4 & 511) / kRate), qs[2] = {0.5411961, 1.3065630};
        for (int i = 0; i < 2; i++) {  // Butterworth high-pass, 4th order
            double d = 1 + k / qs[i] + k * k;
            q_[i] = {1 / d, -2 / d, 2 * (k * k - 1) / d, (1 - k / qs[i] + k * k) / d};
        }
        if (modeOnly) return;
        for (auto &c : hp_) for (auto &b : c) b = Biquad();
        for (Bands &s : bands_) {
            memset(&s, 0, sizeof s);
            std::fill(s.curMin, s.curMin + B, 1e9);
            std::fill(&s.mins[0][0], &s.mins[0][0] + 4 * B, 1e9);
            std::fill(s.Gprev, s.Gprev + B, 1.0);
        }
        memset(ola_, 0, sizeof ola_);
        if (noise_ == kMicNoiseNeural) rnnoise_init(net_, nullptr);  // allocates nothing
        memset(up_, 0, sizeof up_), memset(dry_, 0, sizeof dry_), memset(down_, 0, sizeof down_);
        forget(), inStep(), memset(line_, 0, sizeof line_);
        started_ = runs_ = false, fill_ = waited_ = 0;
        ready_ = noise_ && !steady_ ? H - 1 : 0;
        std::fill(out_, out_ + ready_, 0.0);
    }

    // Every 20 ms: each microphone's noise floor (lowest smoothed level of the last 8 s), and from it its weight in
    // the average: 1 / noise power. Left out: a microphone 6 dB noisier than the median, or 20 dB quieter (dead).
    void weigh() {
        double nf[kMaxCh], sorted[kMaxCh], t[kMaxCh], loud[kMaxCh], sum = 0;
        bool calm = started_;
        for (int c = 0; c < ch_; c++) {
            Floor &f = floor_[c];
            const double P = loud[c] = f.energy / kWindow;
            f.energy = 0;
            if (P > 0) {
                f.S = f.S > 0 ? 0.8 * f.S + 0.2 * P : P;
                f.cur = std::min(f.cur, f.S);
            }
            sorted[c] = nf[c] = sqrt(std::min(f.cur, *std::min_element(f.mins, f.mins + 8)));
            calm &= P < 4 * nf[c] * nf[c];
            if (windows_ % 50 == 49) f.mins[windows_ / 50 % 8] = f.cur, f.cur = 1e9;
        }
        floorN_ = 0;
        if (own()) {
            if (w_[ref_] < 0.02) ref_ = (int)(std::max_element(w_, w_ + ch_) - w_), inStep();  // it went dead or noisy
            if (loud[ref_] > 10 * nf[ref_] * nf[ref_]) steps();
            for (int c = 0; c < ch_; c++) memmove(line_[c], line_[c] + kWindow, sizeof(double) * 2 * kSide);
        }
        whine_.calm(calm, *std::max_element(nf, nf + ch_));
        if (!started_) return;
        std::sort(sorted, sorted + ch_);
        const double med = (sorted[(ch_ - 1) / 2] + sorted[ch_ / 2]) / 2;
        for (int c = 0; c < ch_; c++) sum += t[c] = nf[c] > 2 * med || nf[c] < med / 10 ? 0 : 1 / (nf[c] * nf[c] + 1e-20);
        const double k = std::max(0.01, 1.0 / (windows_ + 1));  // settles at once at the start, then changes over seconds
        for (int c = 0; c < ch_ && sum > 0; c++) w_[c] += k * (t[c] / sum - w_[c]);
        windows_++;
    }

    // Sound from the side reaches the microphones up to 2 samples apart, and a plain average then loses its treble (4 to 7 dB of
    // a voice above 4 kHz). From every 20 ms of voice: how much later each hears it than ref_, by where the two are most alike
    // over about the last second of voice, and with that a short filter that makes them as late as each other.
    void steps() {
        double e[kMaxCh][kWindow + 2 * kSide], power[kMaxCh] = {}, mean = 0;
        for (int c = 0; c < ch_; c++)
            for (int i = 1; i < kWindow + 2 * kSide; i++) e[c][i] = line_[c][i] - 0.97 * line_[c][i - 1], power[c] += e[c][i] * e[c][i];  // more treble
        for (int c = 0; c < ch_; c++) {
            if (c != ref_ && power[c] > 0 && power[ref_] > 0) {
                for (int l = -kLate; l <= kLate; l++) {
                    double s = 0;
                    for (int i = kSide; i < kSide + kWindow; i++) s += e[ref_][i] * e[c][i + l];
                    alike_[c][l + kLate] += 0.02 * (s / sqrt(power[c] * power[ref_]) - alike_[c][l + kLate]);
                }
                double best = 0.5, at = late_[c];  // less alike is an echo, or several sounds at once: that says little
                for (int i = -40; i <= 40; i++) {  // between the samples too: up to 4 either way
                    double s = 0;
                    for (int l = -kLate; l <= kLate; l++) s += alike_[c][l + kLate] * part(i / 10.0 - l, kLate + 1);
                    if (s > best) best = s, at = i / 10.0;
                }
                late_[c] += 0.1 * (at - late_[c]);
            }
            mean += w_[c] * late_[c];
        }
        for (int c = 0; c < ch_; c++) {
            double sum = 0;
            for (int t = 0; t <= 2 * kSide; t++) sum += step_[c][t] = part(t - kSide + late_[c] - mean, kSide + 1);
            for (double &v : step_[c]) v /= sum;
        }
    }
    static double part(double t, double wide) {  // of a sample at t from it
        const double x = 3.14159265358979 * t;
        return fabs(t) >= wide ? 0 : (fabs(t) < 1e-9 ? 1 : sin(x) / x) * (0.5 + 0.5 * cos(x / wide));
    }
    void inStep() {  // as if they were, until a voice is heard
        memset(alike_, 0, sizeof alike_), memset(late_, 0, sizeof late_), memset(step_, 0, sizeof step_);
        for (auto &s : step_) s[kSide] = 1;
    }

    void fft(cd *a, bool inverse) const {
        for (int i = 1, j = 0; i < N; i++) {
            int bit = N >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(a[i], a[j]);
        }
        for (int len = 2; len <= N; len <<= 1)
            for (int i = 0; i < N; i += len)
                for (int j = 0; j < len / 2; j++) {
                    cd w = tw_[j * (N / len)];
                    if (inverse) w = std::conj(w);
                    cd u = a[i + j], v = a[i + j + len / 2] * w;
                    a[i + j] = u + v, a[i + j + len / 2] = u - v;
                }
    }

    // Average over r neighbouring frequencies on either side, mirrored at the ends.
    static void around(const double *x, double *y, int r) {
        for (int k = 0; k < B; k++) {
            double t = 0;
            for (int j = k - r; j <= k + r; j++) t += x[j < 0 ? -j : j >= B ? 2 * (B - 1) - j : j];
            y[k] = t / (2 * r + 1);
        }
    }

    // Ephraim and Malah's log-spectral gain. It leaves plain hiss, where a Wiener gain leaves chirps ("musical noise").
    static double lsa(double xi, double ga) {
        const double w = xi / (1 + xi), v = std::min(std::max(w * ga, 1e-4), 40.0);
        double e;  // exponential integral E1(v), Abramowitz and Stegun 5.1.53 and 5.1.56
        if (v < 1) e = ((((0.00107857 * v - 0.00976004) * v + 0.05519968) * v - 0.24991055) * v + 0.99999193) * v - 0.57721566 - log(v);
        else e = exp(-v) / v * ((((v + 8.5733287401) * v + 18.0590169730) * v + 8.6347608925) * v + 0.2677737343) /
                 ((((v + 9.5733223454) * v + 25.6329561486) * v + 21.0996530827) * v + 3.9584969228);
        return std::min(w * exp(0.5 * e), 1.0);
    }

    // The gain of every frequency for one frame of one signal; P is its power. The noise is followed with a Kalman filter that
    // counts a frame less the more it looks like voice. How much the power varies tells the rest: noise is a bell curve
    // (variance / mean^2 of its power is 1), speech varies more, a held tone hardly at all.
    void gains(Bands &s, const double *P) {
        double all = 0, t1[B], t2[B], t3[B], a[B], v[B];
        for (int k = 0; k < B; k++) all += P[k];
        if (all < 1e-9) {  // digital silence (a muted microphone) says nothing about the noise
            std::fill(s.Gprev, s.Gprev + B, gmin_);
            memcpy(s.Pprev, P, sizeof s.Pprev);
            return;
        }
        for (int k = 0; k < B; k++) {
            if (!s.frame) s.noise[k] = P[k] + 1e-20, s.unsure[k] = 1, s.mean[k] = 1, s.square[k] = 2;
            s.S[k] = s.frame ? 0.87 * s.S[k] + 0.13 * P[k] : P[k];
            s.curMin[k] = std::min(s.curMin[k], s.S[k]);
            a[k] = P[k] / s.noise[k];
            s.mean[k] = 0.956 * s.mean[k] + 0.044 * a[k], s.square[k] = 0.956 * s.square[k] + 0.044 * a[k] * a[k];
            v[k] = s.square[k] / (s.mean[k] * s.mean[k] + 1e-20) - 1;
        }
        const double x = 15.848931924611133;  // voice is assumed 12 dB above the noise
        around(a, t1, 1);
        for (int k = 0; k < B; k++)  // how surely this is noise, not voice (three neighbours judged together)
            a[k] = s.frame < 13 ? 1 : 1 - 1 / (1 + exp(std::min(std::max(1.8 * (log(1 + x) - t1[k] * x / (1 + x)), -50.0), 50.0)));
        if (s.frame > 24) {
            around(s.mean, t1, 6), around(s.square, t2, 6), around(v, t3, 6);
            for (int k = 0; k < B; k++)  // louder than the estimate, but varying like noise, also among its neighbours: learn it soon
                if (t1[k] > 1.4 && t3[k] < 1.25 && t2[k] / (t1[k] * t1[k]) < 2.6) a[k] = 1, s.unsure[k] = std::max(s.unsure[k], 0.075);
        }
        around(v, t3, 1);
        for (int k = 0; k < B; k++) t1[k] = t3[k] < 0.8 && s.mean[k] > 4;  // a tone
        for (int k = 0; k < B; k++) {
            const double u = a[k] * (s.unsure[k] + kDrift), K = u / (u + 1);
            s.noise[k] += K * (std::min(P[k], 30 * s.noise[k]) - s.noise[k]);
            s.unsure[k] = (1 - K) * (s.unsure[k] + kDrift);
            double mn = s.curMin[k];
            for (auto &m : s.mins) mn = std::min(mn, m[k]);
            const bool tone = t1[k] || (k && t1[k - 1]) || (k + 1 < B && t1[k + 1]);
            s.held[k] = tone ? std::min(s.held[k] + 1, 100000) : std::max(s.held[k] - 4, 0);
            // What has not stopped for 2 s is noise; a tone only after 10 s, so singing and music stay.
            if (!tone || s.held[k] > 1000) s.noise[k] = std::max(s.noise[k], 1.5 * mn);
            const double n = s.noise[k] * over_ + 1e-20, ga = P[k] / n, ml = std::max(ga - 1, 0.0);
            double g = lsa(std::max(kKeep * s.Gprev[k] * s.Gprev[k] * s.Pprev[k] / n + (1 - kKeep) * ml, 1e-4), ga);
            a[k] = lsa(std::max(g * g * ga, 1e-4), ga);  // again with this frame's own estimate, so word starts don't lag
            s.voice[k] = 0.8 * s.voice[k] + 0.2 * ml;
            s.Pprev[k] = P[k];
        }
        around(s.voice, t1, 2);
        for (int k = 0; k < B; k++) {  // where the neighbourhood has no voice, down to the lowest gain
            const double z = std::min(std::max(log10(t1[k] + 1e-3) + 0.6, 0.0), 1.0);
            s.Gprev[k] = std::max(gmin_, z == 1 ? a[k] : z == 0 ? gmin_ : pow(a[k], z) * pow(gmin_, 1 - z));
        }
        if (s.frame % 40 == 39) {  // a new 0.4 s stretch for the minimum search
            memcpy(s.mins[s.frame / 40 % 4], s.curMin, sizeof s.curMin);
            std::fill(s.curMin, s.curMin + B, 1e9);
        }
        s.frame = s.frame == 40 * 4 * 1000 ? 40 * 4 : s.frame + 1;  // counts on without ever overflowing
    }

    void forget() {  // how the voice reaches the microphones: until it is heard, alike
        for (auto &h : hear_) std::fill(h, h + B, cd(1));
        std::fill(own_, own_ + B, 1.0), std::fill(both_, both_ + B, 1.0);
    }

    // One frame of noise suppression. Background sound is lowered by at most floorDb, never removed outright.
    // Sound from the side reaches the microphones at different times, and a plain average then loses its treble (7 to 9 dB
    // above 4.5 kHz at a desk). So every frequency learns from the voice how it reaches each microphone compared
    // with one of them (ref_), and they are added in step, at the level that one hears.
    void hop() {
        cd sum[N] = {}, F[N], X[kMaxCh][B];
        const bool removed = removed_;
        double P[B], all[B];  // all: the power added in step
        for (int c = 0; c < ch_; c += 2) {  // two microphones in one transform
            const bool two = c + 1 < ch_;
            for (int i = 0; i < N; i++) F[i] = cd(in_[c][i], two ? in_[c + 1][i] : 0) * win_[i];
            fft(F, false);
            for (int k = 0; k < B; k++) {
                const cd a = F[k], b = std::conj(F[(N - k) % N]);
                X[c][k] = (a + b) * 0.5;
                if (two) X[c + 1][k] = (a - b) * cd(0, -0.5);
            }
        }
        for (int c = 0; c < ch_; c++) memmove(in_[c], in_[c] + H, sizeof(double) * (N - H));
        if (w_[ref_] < 0.02) ref_ = (int)(std::max_element(w_, w_ + ch_) - w_), forget();  // it went dead or noisy
        if (noise_ == 1)
            for (int c = 0; c < ch_; c++) {
                for (int k = 0; k < B; k++) P[k] = std::norm(X[c][k]);
                gains(bands_[c], P);
            }
        for (int k = 0; k < B; k++) {
            cd y;
            for (int c = 0; c < ch_; c++) {
                const cd one = w_[c] * std::conj(hear_[c][k]) * X[c][k];
                y += one, sum[k] += (noise_ == 1 ? bands_[c].Gprev[k] : 1) * one;
            }
            const double level = own_[k] / both_[k];
            if (removed && noise_ == 1) sum[k] = y - sum[k];
            sum[k] *= sqrt(level), all[k] = std::norm(y), P[k] = all[k] * level;
        }
        const Bands &heard = bands_[noise_ == 1 ? ref_ : 0];
        if (noise_ != 1) {
            gains(bands_[0], P);
            for (int k = 0; k < B; k++) sum[k] *= removed ? 1 - bands_[0].Gprev[k] : bands_[0].Gprev[k];
        }
        for (int k = 0; k < B; k++) {
            double t = 0;
            for (int c = 0; c < ch_; c++) t += std::norm(X[c][k]);
            if (heard.voice[k] < 3 || heard.Pprev[k] < 4 * heard.noise[k] || t < 1e-12) continue;
            const double a = 0.01, s = ch_ / t;  // over 1 s of voice, every frame counting alike
            for (int c = 0; c < ch_; c++) hear_[c][k] += a * (X[c][k] * std::conj(X[ref_][k]) * s - hear_[c][k]);
            own_[k] += a * (std::norm(X[ref_][k]) * s - own_[k]), both_[k] += a * (all[k] * s - both_[k]);
        }
        for (int k = 1; k < N / 2; k++) sum[N - k] = std::conj(sum[k]);
        fft(sum, true);
        for (int i = 0; i < H + V; i++) ola_[i] += sum[N - H - V + i].real() / N * back_[i];
        for (int i = 0; i < H; i++) give(ola_[i]);
        memmove(ola_, ola_ + H, sizeof(double) * V);
        memset(ola_ + V, 0, sizeof(double) * H);
        fill_ = 0;
    }

    // 10 ms through RNNoise, a small neural network trained on voices in noise (Xiph.Org, BSD licence), which works at 48 kHz.
    // The sound before it is mixed back in at floorDb. Delay: 2 x kTaps / 3 for the two filters and 960 / 3 in RNNoise.
    void neural() {
        float in[3 * kNet], out[3 * kNet];
        for (int i = 0; i < 3 * kNet; i++) {
            double v = 0;
            for (int k = i % 3, j = kHist + i / 3; k <= 2 * kTaps; k += 3, j--) v += fir_[k] * up_[j];
            in[i] = (float)(v * 3 * 32768);
        }
        memcpy(dry_ + 960, in, sizeof in);
        rnnoise_process_frame(net_, out, in);
        if (removed_)  // RNNoise filters rumble out first, which shifts low voices in time: the same here, or they would be heard
            for (int i = 0; i < 3 * kNet; i++) {
                const double x = dry_[i], y = x + hum_[0];
                hum_[0] = hum_[1] - 2 * x + 1.99599 * y, hum_[1] = x - 0.99600 * y;
                down_[2 * kTaps + i] = (float)((1 - gmin_) * (y - out[i]));
            }
        else for (int i = 0; i < 3 * kNet; i++) down_[2 * kTaps + i] = (float)((1 - gmin_) * out[i] + gmin_ * dry_[i]);
        for (int i = 0; i < kNet; i++) {
            double v = 0;
            for (int k = 0; k <= 2 * kTaps; k++) v += fir_[k] * down_[2 * kTaps + 3 * i - k];
            give(v / 32768);
        }
        memmove(up_, up_ + kNet, sizeof(float) * kHist);
        memmove(dry_, dry_ + 3 * kNet, sizeof(float) * 960);
        memmove(down_, down_ + 3 * kNet, sizeof(float) * 2 * kTaps);
        fill_ = 0;
    }

    DenoiseState *net_ = rnnoise_create(nullptr);
    float fir_[2 * kTaps + 1], up_[kHist + kNet], dry_[960 + 3 * kNet], down_[2 * kTaps + 3 * kNet];  // the last three with what is left of before

    std::atomic<uint32_t> want_{0};
    std::atomic<bool> removed_{false};
    std::atomic<double> tell_{0};
    double video_ = 0;
    double hum_[2] = {};
    uint32_t cfg_ = kNone;
    int ch_ = kMaxCh, noise_ = 0, ref_ = 0, fill_ = 0, waited_ = 0, ready_ = 0, floorN_ = 0;
    unsigned windows_ = 0;
    double gmin_ = 1, over_ = 1;
    bool voice_ = false, started_ = false, runs_ = false, steady_ = false;
    Coef q_[2] = {};
    Biquad hp_[kMaxCh][2];
    Floor floor_[kMaxCh];
    Whine whine_;
    double w_[kMaxCh] = {};
    static constexpr int kLate = 6;
    double line_[kMaxCh][2 * kSide + kWindow] = {}, step_[kMaxCh][2 * kSide + 1] = {};  // the last samples; the filter that puts each in step
    double alike_[kMaxCh][2 * kLate + 1] = {}, late_[kMaxCh] = {};
    Bands bands_[kMaxCh];
    cd hear_[kMaxCh][B];  // the voice at each microphone against ref_'s
    double own_[B], both_[B];  // the voice's power at ref_, and added in step
    double win_[N], back_[H + V], in_[kMaxCh][N] = {}, ola_[H + V] = {}, out_[kRoom] = {};
    cd tw_[N / 2];
};

} // namespace ps3eye
