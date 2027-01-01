// The settings app's picture of the sound: the last 10 seconds of the untouched microphone, of what apps get and of what the noise filter takes away, as levels
// (in dB, so that noise far below the voice shows too) and as a spectrogram of each. New sound comes in at the right edge as the
// microphone delivers it, in uneven portions; the picture as a whole moves with the clock (advance()), so it glides.
#pragma once
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <math.h>
#include <stdio.h>
#include <algorithm>
#include <complex>
#include <string>
#include <vector>

namespace ps3eye {

class SoundGraph {
public:
    static constexpr int kRate = 16000, N = 512, H = 128, B = N / 2, W = 10 * kRate / H,  // W: columns that show, one for every H samples
                         kLag = 10, kAll = W + 2 * kLag;                              // shown this much late (80 ms), so that there is always sound at the edge
    enum Lane { kRaw, kClean, kRemoved, kLanes };

    SoundGraph() {
        for (Trace &t : t_) t.in.assign(N, 0), t.px.assign((size_t)kAll * B, 0), t.db.assign(kAll, kNone);
        for (int i = 0; i < N; i++) win_[i] = (float)(0.5 - 0.5 * cos(kTurn * i / N));
        for (int i = 0; i < 256; i++) colours_[i] = colour(-105 + i / 255.0 * 80);
        for (int i = 0; i < N / 2; i++) tw_[i] = std::polar(1.0f, (float)(-kTurn * i / N));
    }

    bool shown[kLanes] = {true, true, true};  // which ones paint() draws

    void add(Lane lane, const std::vector<float> &x) {
        Trace &t = t_[lane];
        t.in.insert(t.in.end(), x.begin(), x.end());
        if (t.in.size() > (size_t)N + kAll * H) t.in.erase(t.in.begin(), t.in.end() - (N + kAll * H));
        const int n = (int)(t.in.size() - N) / H;
        if (!n) return;
        t.db.erase(t.db.begin(), t.db.begin() + n);
        for (int c = 0; c < n; c++) {
            const float *p = &t.in[(size_t)(c + 1) * H];
            std::complex<float> f[N];
            double sum = 1e-12;  // -120 dB
            for (int i = 0, r = 0; i < N; i++) {
                f[r] = p[i] * win_[i], sum += p[i] * p[i] / N;
                for (int bit = N / 2; (r ^= bit) < bit && bit; bit >>= 1) {}  // r counts up with its bits reversed
            }
            for (int len = 2; len <= N; len *= 2)
                for (int i = 0; i < N; i += len)
                    for (int k = 0; k < len / 2; k++) {
                        const auto a = f[i + k], b = f[i + k + len / 2] * tw_[k * (N / len)];
                        f[i + k] = a + b, f[i + k + len / 2] = a - b;
                    }
            t.db.push_back((float)(10 * log10(sum)));
            for (int k = 0; k < B; k++) t.px[(size_t)(B - 1 - k) * kAll + (t.count + c) % kAll] = (uint8_t)((std::min)((std::max)((20 * log10(std::abs(f[k]) / (N / 4) + 1e-9) + 105) / 80, 0.0), 1.0) * 255 + 0.5);
        }
        t.in.erase(t.in.begin(), t.in.begin() + n * H);
        t.count += n, t.fresh = (std::min)(t.fresh + n, kAll);
    }

    // Time moves on. The clock moves the picture; how much sound came in only corrects it, slowly.
    void advance(double seconds) {
        for (Trace &t : t_) {
            t.edge += seconds * kRate / H;
            const double off = (double)(t.count - kLag) - t.edge;
            if (fabs(off) > 5 * kLag) t.edge = (double)(t.count - kLag);  // started or stopped
            else t.edge = (std::min)(t.edge + off * (std::min)(seconds, 1.0), (double)t.count);
        }
        since_ += seconds;
    }
    double edge(Lane lane) const { return t_[lane].edge; }  // the time at the right edge, in columns

    // The level (dB; the loudest possible tone has -3) of the quiet and the loud tenth of the time; false until a second was heard.
    bool range(Lane lane, double &quiet, double &loud) const {
        std::vector<float> v;
        for (float d : t_[lane].db) if (d > kNone) v.push_back(d);
        if (v.size() < kRate / H) return false;
        std::sort(v.begin(), v.end());
        quiet = v[v.size() / 10], loud = v[v.size() * 9 / 10];
        return true;
    }
    // The frequency (Hz) that is strongest in the newest column.
    int strongest(Lane lane) const {
        auto light = [&](int k) { return t_[lane].px[(size_t)(B - 1 - k) * kAll + (t_[lane].count + kAll - 1) % kAll]; };
        int best = 0;
        for (int k = 1; k < B; k++) if (light(k) > light(best)) best = k;
        return best * kRate / N;
    }

    void paint(ID2D1RenderTarget *to, IDWriteFactory *write, IDWriteTextFormat *font, float row) {
        const D2D1_SIZE_F size = to->GetSize();
        const float w = size.width, h = size.height, levels = h / 4, step = w / W;
        const int lanes = shown[0] + shown[1] + shown[2];
        const float top = lanes * row, high = (h - 2 * lanes * row - levels) / (std::max)(lanes, 1);
        ComPtr<ID2D1SolidColorBrush> ink;
        ComPtr<ID2D1Factory> factory;
        to->GetFactory(&factory);
        to->Clear(D2D1::ColorF(0x0C0C0C));
        if (FAILED(to->CreateSolidColorBrush(D2D1::ColorF(0), &ink))) return;
        const uint32_t colours[kLanes] = {0xAAAFB9, 0x55B6E9, 0xF0B050}, grid = 0x3C3E44;
        const wchar_t *const names[kLanes] = {L"The microphone, untouched", L"What apps get", L"Removed noise"};
        int next = 0;  // the texts always come in the same order, and most are the same as in the last picture
        auto text = [&](float x, float y, uint32_t c, const wchar_t *s) {
            Label &l = labels_[next++];
            if (!l.set || l.said != s) {
                l.said = s, l.set.Reset();
                if (FAILED(write->CreateTextLayout(s, (UINT32)wcslen(s), font, 1e4f, row, &l.set))) return;
            }
            ink->SetColor(D2D1::ColorF(c));
            to->DrawTextLayout({x, y}, l.set.Get(), ink.Get());
        };
        auto line = [&](float y, float to_) {
            ink->SetColor(D2D1::ColorF(grid));
            to->DrawLine({0, floorf(y) + 0.5f}, {to_, floorf(y) + 0.5f}, ink.Get());
        };
        wchar_t s[128];
        for (int db = -20; db > -100; db -= 20) {  // levels: 0 dB at the top, -100 at the bottom
            const float y = top - levels * db / 100;
            line(y, w);
            swprintf_s(s, L"%d dB", db);
            text(4, y, 0x6E727A, s);
        }
        const bool said = since_ >= 0.5;  // the figures, twice a second: faster than that they can't be read
        if (said) since_ = 0;
        for (int i = 0, at = 0; i < kLanes; i++) {
            Trace &t = t_[i];
            double quiet, loud;
            if (said) {
                if (range((Lane)i, quiet, loud)) swprintf_s(t.said, L"%s: quiet moments %.0f dB, loud moments %.0f dB", names[i], quiet, loud);
                else wcscpy_s(t.said, names[i]);
            }
            if (!shown[i]) continue;
            text(4, at * row + 2, colours[i], t.said);
            const float left = w - (float)(t.edge - (t.count - kAll)) * step;  // where the first column starts
            // The levels' curve: made when there is new sound, and moved in between.
            if (t.curveAt != t.count || t.curveW != w || t.curveH != h) {
                t.curve.Reset(), t.curveAt = t.count, t.curveW = w, t.curveH = h;
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(factory->CreatePathGeometry(&t.curve)) && SUCCEEDED(t.curve->Open(&sink))) {
                    bool begun = false;
                    for (int c = 0; c < kAll; c++) {
                        if (t.db[c] <= kNone) continue;
                        const D2D1_POINT_2F p = {(c + 0.5f) * step, top + levels * (std::min)(-t.db[c], 100.0f) / 100};
                        if (begun) sink->AddLine(p);
                        else sink->BeginFigure(p, D2D1_FIGURE_BEGIN_HOLLOW), begun = true;
                    }
                    if (begun) sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    if (FAILED(sink->Close()) || !begun) t.curve.Reset();
                }
            }
            if (t.curve) {
                ink->SetColor(D2D1::ColorF(colours[i]));
                to->SetTransform(D2D1::Matrix3x2F::Translation(left, 0));
                to->DrawGeometry(t.curve.Get(), ink.Get(), 1);
                to->SetTransform(D2D1::Matrix3x2F::Identity());
            }
            // The spectrogram: 0 to 8 kHz upwards.
            const float y = top + levels + at++ * (row + high), y0 = y + row;
            text(4, y + 2, colours[i], names[i]);
            // Only new columns go to the graphics card. Each is written twice, kAll apart, so that all of them are in one piece wherever they begin.
            if (!t.bmp) to->CreateBitmap(D2D1::SizeU(2 * kAll, B), D2D1::BitmapProperties({DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}), &t.bmp), t.fresh = kAll;
            if (t.bmp) {
                const UINT end = (UINT)(t.count % kAll);  // where the next column goes, so the oldest is there
                std::vector<uint32_t> px;
                for (UINT n; t.fresh; t.fresh -= n) {
                    const UINT from = (end + kAll - t.fresh) % kAll;
                    n = (std::min)((UINT)t.fresh, kAll - from);
                    px.resize((size_t)n * B);
                    for (UINT i = 0; i < n * B; i++) px[i] = colours_[t.px[(size_t)(i / n) * kAll + from + i % n]];
                    for (UINT x : {from, from + kAll}) {
                        const D2D1_RECT_U where = {x, 0, x + n, B};
                        t.bmp->CopyFromMemory(&where, px.data(), n * 4);
                    }
                }
                to->DrawBitmap(t.bmp.Get(), D2D1::RectF(left, y0, left + kAll * step, y0 + high), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                               D2D1::RectF((float)end, 0, (float)(end + kAll), B));
            }
            for (int k : {2, 4, 6}) {
                line(y0 + high * (8 - k) / 8, w / 60);
                swprintf_s(s, L"%d kHz", k);
                text(w / 60 + 4, y0 + high * (8 - k) / 8 - row / 2, 0xC8CBD2, s);
            }
        }
    }
    void lost() { for (Trace &t : t_) t.bmp.Reset(), t.curve.Reset(), t.curveAt = -1; }  // the target that paint() drew to is gone

private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    static constexpr double kTurn = 2 * 3.14159265358979;
    static constexpr float kNone = -999;
    struct Trace {
        std::vector<float> in, db;  // samples: the last N shown, then those not shown yet; the level of each column
        std::vector<uint8_t> px;    // the spectrogram, 8 kHz at the top; column c is at c % kAll. Levels in 0.3 dB, see colours_
        long long count = 0;        // columns so far
        double edge = 0;            // of these, how many have passed the right edge
        int fresh = 0;              // the newest columns that the bitmap doesn't have
        ComPtr<ID2D1Bitmap> bmp;
        ComPtr<ID2D1PathGeometry> curve;
        long long curveAt = -1;     // the count and the picture's size that it was made for
        float curveW = 0, curveH = 0;
        wchar_t said[128] = L"";
    } t_[kLanes];
    struct Label {
        std::wstring said;
        ComPtr<IDWriteTextLayout> set;
    } labels_[4 + 5 * kLanes];
    double since_ = 1;  // seconds since the figures were renewed
    uint32_t colours_[256];  // of the levels from -105 to -25 dB
    float win_[N];
    std::complex<float> tw_[N / 2];

    // Black at -105 dB over blue and yellow to white at -25 (that is what px keeps); hiss at -55 dB in all has about -77 in each frequency.
    static uint32_t colour(double db) {
        static const int stops[5][3] = {{12, 12, 12}, {30, 45, 120}, {85, 182, 233}, {250, 215, 90}, {255, 255, 255}};
        const double at = (std::min)((std::max)((db + 105) / 80 * 4, 0.0), 3.999);
        const int i = (int)at;
        uint32_t v = 0;
        for (int c = 0; c < 3; c++) v = v << 8 | (uint32_t)(stops[i][c] + (stops[i + 1][c] - stops[i][c]) * (at - i));
        return v;
    }
};

} // namespace ps3eye
