#include <algorithm>
#include "tasks.h"
#include <math.h>
#include <wchar.h>

namespace ps3eye {

using namespace preview;

void PreviewWriter::close() {
    if (hdr_) UnmapViewOfFile(hdr_);
    if (map_) CloseHandle(map_);
    if (event_) CloseHandle(event_);
    hdr_ = nullptr, map_ = event_ = nullptr;
}

void PreviewWriter::frame(const uint8_t *bayer, int w, int h, int fps, const Camera &cam, const Camera::Live &live) {
    if (!hdr_) {
        if (wait_-- > 0) return;
        wait_ = 30;  // about twice a second
        map_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kMapping);
        if (!map_) return;
        event_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, kEvent);
        hdr_ = (Header *)MapViewOfFile(map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kSize);
        if (!hdr_ || !event_ || hdr_->magic != kMagic) { close(); return; }
        wchar_t path[MAX_PATH] = L"";
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        const wchar_t *name = wcsrchr(path, L'\\');
        wcsncpy_s(hdr_->app, name ? name + 1 : path, _TRUNCATE);
    }
    if (GetTickCount64() - (ULONGLONG)hdr_->readerTick > 3000) { close(); return; }  // the window closed
    if (wcsncmp(hdr_->camera, cam.id().c_str(), 64)) return;  // it looks at another camera
    if ((uint64_t)w * h > (std::min)(hdr_->capacity, (uint32_t)(kMaxW * kMaxH))) return;  // the reader's word for it, and never past what is mapped here
    InterlockedIncrement(&hdr_->seq);
    hdr_->w = w, hdr_->h = h, hdr_->fps = fps | (cam.askedWidth() == Camera::kNarrow) << 16;
    hdr_->wb[0] = live.red, hdr_->wb[1] = live.green, hdr_->wb[2] = live.blue;
    hdr_->exposure = live.exposure, hdr_->gain = live.gain, hdr_->lift = live.lift, hdr_->reserve = live.reserve;
    hdr_->lines = live.lines, hdr_->turn = live.turn, hdr_->light = live.light, hdr_->own = live.own, hdr_->redTimes = live.redTimes, hdr_->blueTimes = live.blueTimes, hdr_->squeezed = live.squeezed;
    memcpy(hdr_ + 1, bayer, (size_t)w * h);
    InterlockedIncrement(&hdr_->seq);
    SetEvent(event_);
}

PreviewReader::~PreviewReader() {
    if (hdr_) UnmapViewOfFile(hdr_);
    if (map_) CloseHandle(map_);
    if (event_) CloseHandle(event_);
}

bool PreviewReader::create() {
    map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kSize, kMapping);
    event_ = CreateEventW(nullptr, FALSE, FALSE, kEvent);
    if (!map_ || !event_) return false;
    hdr_ = (Header *)MapViewOfFile(map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kSize);
    if (!hdr_) return false;
    hdr_->capacity = kMaxW * kMaxH;
    hdr_->readerTick = (LONG64)GetTickCount64();
    hdr_->magic = kMagic;
    return true;
}

void PreviewReader::want(const std::wstring &camera) { if (hdr_) wcsncpy_s(hdr_->camera, camera.c_str(), _TRUNCATE); }

bool PreviewReader::read(std::vector<uint8_t> &out, int &w, int &h, int &fps, std::wstring &app, Camera::Live &live, DWORD timeoutMs) {
    if (!hdr_) return false;
    hdr_->readerTick = (LONG64)GetTickCount64();
    WaitForSingleObject(event_, timeoutMs);
    for (int attempt = 0; attempt < 3; attempt++) {
        LONG s = hdr_->seq;
        if ((s & 1) || s == lastSeq_) return false;
        int fw = hdr_->w, fh = hdr_->h;
        if ((fw != 320 && fw != 640) || fh != fw * 3 / 4) return false;  // written by another process
        out.resize((size_t)fw * fh);
        memcpy(out.data(), hdr_ + 1, out.size());
        fps = hdr_->fps & 0xFFFF, narrow_ = hdr_->fps >> 16 & 1;
        live = {hdr_->exposure, hdr_->gain, hdr_->wb[0], hdr_->wb[1], hdr_->wb[2], hdr_->lift, hdr_->reserve, hdr_->lines, hdr_->turn, hdr_->light, hdr_->own, hdr_->redTimes, hdr_->blueTimes, hdr_->squeezed != 0};
        if (!(live.lift >= 1 && live.lift <= 32)) live.lift = 1;  // written by another process
        if (!(live.reserve >= 1 && live.reserve <= 2)) live.reserve = 1;
        if (!(live.light > 0 && live.light <= 1000 && live.turn >= Camera::kNoTurn && live.turn <= Camera::kShort)) live.light = 1, live.turn = Camera::kNoTurn;
        for (float *f : {&live.own, &live.redTimes, &live.blueTimes}) if (!(*f > 0 && *f <= 300)) *f = 1;
        wchar_t a[64];
        memcpy(a, (const void *)hdr_->app, sizeof a);
        a[63] = 0;
        MemoryBarrier();
        if (hdr_->seq != s) continue;  // overwritten while copying
        lastSeq_ = s, w = fw, h = fh, app = a;
        const bool same = live.turn && live.turn == lastTurn_, again = same && same_;
        same_ = same && !again, lastTurn_ = live.turn;
        if (again) return false;  // the next one is of the other kind; only once, in case the app has no others
        return true;
    }
    return false;
}

void FrameTasks::begin(Camera *cam, Processor &proc, const std::wstring &camera, int w, int fps) {
    end(proc);
    of_ = camera;
    const Kept k = keptFor(of_);
    proc.resume(k);
    auto_ = AutoControl();
    if (cam) auto_.resume(*cam, loadSettings(of_), k, w, Camera::rateFor(w, fps));
}

void FrameTasks::end(const Processor &proc) {
    if (of_.empty()) return;
    Kept k = keptFor(of_);
    auto_.keep(k), proc.keep(k), keep(of_, k);
    of_.clear();
}

void FrameTasks::settingsChanged(const std::wstring &camera) {
    if (camera != camera_) calibrating_ = false;
    camera_ = camera, s_ = loadSettings(camera);
    if (!calibrating_ && calibration(camera) == kCalRequested) calibrating_ = true, cal_.reset();
}

void FrameTasks::frame(const uint8_t *bayer, int w, int h, int fps, Camera *cam) {
    Camera::Live l = {};
    if (cam) l = cam->live();
    if (share_ && cam) {
        preview_.frame(bayer, w, h, fps, *cam, l);
    }
    if (cam) auto_.frame(bayer, w, h, fps, *cam, s_);
    if (!calibrating_ || l.turn == Camera::kLong) return;  // which may be blown out
    cal_.add(bayer, w, h);
    if (cal_.frames() < ShadingCalibrator::kFrames) return;
    calibrating_ = false;
    uint16_t map[kShadeN];
    int r = cal_.finish(map);
    if (r == kCalDone) {
        saveShading(map, camera_);
        Settings s = loadSettings(camera_);
        s.shading = 1;
        saveSettings(s, camera_);
    }
    setCalibration(r, camera_);
}

} // namespace ps3eye

namespace ps3eye {

// Countries on 60 Hz mains (ISO 3166 two-letter codes); the rest of the world is on 50 Hz.
// Japan is split (east 50, west 60) and stays on 50.
double AutoControl::bandPeriod(const Settings &s, int width, int fps) {
    const int hz = mainsHz(s);
    if ((!s.flickerSoft && !Camera::takesTurns(s, fps)) || !hz || fps <= 0) return 0;  // two exposures are never both whole cycles
    const double rate = Camera::exactRate(width, fps), step = 2.0 * hz / rate;  // light cycles per frame
    if (fabs(step - lround(step)) < 0.1) return 0;
    return (width == 320 ? 278 : 510) * rate / (2.0 * hz);
}

int AutoControl::mainsHz(const Settings &s) {
    if (s.antiFlicker == kFlickerOff || s.lowLatency) return 0;  // low latency: no whole-cycle exposures
    if (s.antiFlicker == kFlicker50) return 50;
    if (s.antiFlicker == kFlicker60) return 60;
    static int region = 0;
    if (!region) {
        wchar_t iso[8] = L"";
        GetGeoInfoW(GetUserGeoID(GEOCLASS_NATION), GEO_ISO2, iso, 8, 0);
        static const wchar_t *const k60[] = {L"US", L"CA", L"MX", L"GT", L"SV", L"HN", L"NI", L"CR", L"PA", L"CU", L"DO",
                                             L"HT", L"PR", L"BS", L"BZ", L"BM", L"KY", L"TT", L"CO", L"VE", L"EC", L"PE",
                                             L"BR", L"SR", L"GY", L"KR", L"TW", L"PH", L"SA", L"LR", L"GU", L"AS", L"VI",
                                             L"FM", L"MH", L"PW", L"MP", L"AG", L"KN", L"LC", L"VC", L"AI", L"MS", L"VG"};
        region = 50;
        for (auto c : k60)
            if (!_wcsicmp(c, iso)) region = 60;
    }
    return region;
}

// Light colour to sensor gains: the Planckian locus (Kim et al. 2002) in linear sRGB, scaled so
// that 2700 K matches what our automatic white balance found under a 2700 K bulb.
// shortcut: one measured point; kSlope 0.6 is an estimate (camera filters overlap more than
// sRGB's primaries, so its colours change less with the light). Measure daylight to fix it.
void AutoControl::kelvinGains(int kelvin, double rgb[3]) {
    auto srgb = [](double t, double c[3]) {
        double x = t <= 4000 ? -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910
                             : -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
        double y = t <= 2222 ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
                 : t <= 4000 ? -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867
                             : 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
        double X = x / y, Z = (1 - x - y) / y;
        c[0] = 3.2406 * X - 1.5372 - 0.4986 * Z;
        c[1] = -0.9689 * X + 1.8758 + 0.0415 * Z;
        c[2] = 0.0557 * X - 0.2040 + 1.0570 * Z;
    };
    const double kRef = 2700, kRefRG = kRefRedOverGreen, kRefBG = kRefBlueOverGreen, kSlope = 0.6;
    double a[3], b[3];
    srgb(kelvin < 2000 ? 2000 : kelvin > 10000 ? 10000 : kelvin, a);
    srgb(kRef, b);
    double rg = kRefRG * pow((a[1] / a[0]) / (b[1] / b[0]), kSlope), bg = kRefBG * pow((a[1] / a[2]) / (b[1] / b[2]), kSlope);
    rg = fmin(fmax(rg, 1 / 6.0), 6), bg = fmin(fmax(bg, 1 / 6.0), 6);  // keeps green's gain usable
    double g = 128, top = fmax(g, fmax(rg * g, bg * g / Camera::kBlueBoost));
    if (top > 255) g *= 255 / top;
    rgb[0] = rg * g, rgb[1] = g, rgb[2] = bg * g;
}

int AutoControl::kelvinOf(int red, int green, int blue) {
    if (red <= 0 || green <= 0 || blue <= 0) return 0;
    double lr = log((double)red / green), lb = log((double)blue / green), best = 1e30;
    int kb = 0;
    for (int k = 2000; k <= 10000; k += 100) {  // nearest point on the Kelvin line (a green/magenta tint is ignored)
        double c[3];
        kelvinGains(k, c);
        double dr = log(c[0] / c[1]) - lr, db = log(c[2] / c[1]) - lb, d = dr * dr + db * db;
        if (d < best) best = d, kb = k;
    }
    return kb;
}

// The pattern seen at several exposures (in lines) as a part that stays and a part that slides with the exposure (see
// DarkMaps): each in turn is what the other leaves on average. One exposure: all of it stays.
void splitDark(const std::vector<std::vector<float>> &maps, const std::vector<int> &exposures, int lines, DarkMaps &m) {
    const int w = m.w, h = m.h, np = w * h, n = (int)maps.size();
    std::vector<float> a(np), b(n > 1 ? (size_t)lines * w : 0);
    for (int round = 0; round < (n > 1 ? 200 : 1); round++) {
        std::fill(a.begin(), a.end(), 0.0f);
        for (int k = 0; k < n; k++)
            for (int y = 0; y < h; y++) {
                const float *p = &maps[k][(size_t)y * w], *s = n > 1 ? &b[(size_t)((y + exposures[k]) % lines) * w] : nullptr;
                for (int x = 0; x < w; x++) a[(size_t)y * w + x] += (p[x] - (s ? s[x] : 0)) / n;
            }
        if (n < 2) break;
        std::vector<int> hits(lines);
        for (int k = 0; k < n; k++) for (int y = 0; y < h; y++) hits[(y + exposures[k]) % lines]++;
        std::fill(b.begin(), b.end(), 0.0f);
        for (int k = 0; k < n; k++)
            for (int y = 0; y < h; y++) {
                const int row = (y + exposures[k]) % lines;
                const float *p = &maps[k][(size_t)y * w], *f = &a[(size_t)y * w];
                for (int x = 0; x < w; x++) b[(size_t)row * w + x] += (p[x] - f[x]) / hits[row];
            }
    }
    auto q6 = [](float v) { return (int16_t)lround(v < -16383 ? -16383 : v > 16383 ? 16383 : v); };
    m.lines = n > 1 ? lines : 0;
    m.fixed.resize(np), m.sliding.resize(b.size());
    std::transform(a.begin(), a.end(), m.fixed.begin(), q6);
    std::transform(b.begin(), b.end(), m.sliding.begin(), q6);
}

bool biasMap(const std::vector<float> &a, const std::vector<float> &b, const std::vector<float> &c, bool pixels, DarkMaps &m) {
    const int w = m.w, h = m.h, n = w * h;
    std::vector<float> one(n), light(n), smooth(n);
    double chance = 0, change = 0;  // variances: of `one` by chance, of the light from pixel to pixel
    for (int i = 0; i < n; i++) one[i] = (a[i] + b[i]) / 2, light[i] = (c[i] - one[i]) / 4, chance += (a[i] - b[i]) * (a[i] - b[i]) / 4 / n;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {  // the mean of 5 x 5 pixels of the same colour
            float sum = 0;
            int k = 0;
            for (int v = (std::max)(y & 1, y - 4); v < h && v <= y + 4; v += 2)
                for (int u = (std::max)(x & 1, x - 4); u < w && u <= x + 4; u += 2) sum += light[(size_t)v * w + u], k++;
            const float s = smooth[(size_t)y * w + x] = sum / k, d = light[(size_t)y * w + x] - s;
            change += d * d / n;
        }
    // c has a quarter of the frames of `one`, so 4 times its chance, and `light` (4 + 1) / 16.
    const double fine = (std::max)(0.0, 1 - chance * 5 / 16 / (std::max)(change, 1e-9));
    std::vector<uint8_t> good(n);
    double level[4] = {}, count[4] = {}, strength = 0, used = 0;
    for (int i = 0; i < n; i++) {
        const int p = (i / w & 1) * 2 + (i % w & 1);
        one[i] -= (float)(smooth[i] + fine * (light[i] - smooth[i]));
        if ((good[i] = c[i] < 200 * 64) != 0) level[p] += one[i], count[p]++, used++;
    }
    if (used < n / 2.0) return false;
    for (int i = 0; i < n; i++) { const int p = (i / w & 1) * 2 + (i % w & 1); one[i] -= (float)(level[p] / (std::max)(1.0, count[p])); }
    std::vector<double> row(h), col(w);
    for (int y = 0; y < h; y++) {
        int k = 0;
        for (int x = 0; x < w; x++) if (good[(size_t)y * w + x]) row[y] += one[(size_t)y * w + x], k++;
        row[y] = k > w / 8 ? row[y] / k : 0;
    }
    for (int x = 0; x < w; x++) {
        int k = 0;
        for (int y = 0; y < h; y++) if (good[(size_t)y * w + x]) col[x] += one[(size_t)y * w + x] - row[y], k++;
        col[x] = k > h / 8 ? col[x] / k : 0;
    }
    for (int i = 0; i < n; i++) if (good[i]) { const double d = one[i] - row[i / w] - col[i % w]; strength += d * d / used; }
    const double left = chance * ((1 + fine / 4) * (1 + fine / 4) + fine * fine / 4), share = pixels ? (std::max)(0.0, 1 - left / (std::max)(strength, 1e-9)) : 0;
    m.lines = 0, m.sliding.clear(), m.fixed.resize(n);
    for (int i = 0; i < n; i++) {
        const double rc = row[i / w] + col[i % w], v = rc + (good[i] ? share * (one[i] - rc) : 0);
        m.fixed[i] = (int16_t)lround(v < -16383 ? -16383 : v > 16383 ? 16383 : v);
    }
    return true;
}

// For bias frames: what apps are offered.
static const DarkModes kBiasModes = {{640, 135}, {640, 120}, {640, 100}, {640, 90}, {640, 75}, {640, 60}, {640, 50}, {640, 33}, {640, 30}, {640, 15},
    {320, 375}, {320, 300}, {320, 250}, {320, 225}, {320, 187}, {320, 150}, {320, 125}, {320, 100}, {320, 90}, {320, 75}, {320, 60}, {320, 30}};

DarkModes biasModes(const std::wstring &camera) {
    DarkModes modes;
    for (auto m : kBiasModes) if (!hasDark(camera, m.first, m.second)) modes.push_back(m);
    return modes;
}

DarkMode darkMode(int width, int fps) {
    if (width == Camera::kNarrow) width = 640;  // the middle of those
    return {width, darkRate(width, Camera::rateFor(width, fps))};
}

DarkModes darkModes() {
    DarkModes modes;
    for (int w : {640, 320})
        for (int f : Camera::rates(w))
            if (const DarkMode m = darkMode(w, f); std::find(modes.begin(), modes.end(), m) == modes.end()) modes.push_back(m);
    return modes;
}

void darkOrder(const std::wstring &camera, DarkModes &modes, DarkMode now) {
    std::stable_partition(modes.begin(), modes.end(), [&](const DarkMode &m) { return m == now; });
    std::stable_partition(modes.begin(), modes.end(), [&](const DarkMode &m) { return darkState(camera, m.first, m.second) != kDarkSaved; });
}

// The map's own noise is subtracted too, as a pattern that never moves: at gain 63 (about 25 codes a frame in the dark) 128
// frames leave 2.2 codes, 1024 leave 0.8, 2048 leave 0.6.
struct DarkPlan { int w, fps, frames; std::vector<int> exposures; double seconds; };
static const int kLevel = 128;  // frames for each black level

static DarkPlan darkPlan(int w, int fps, bool alone) {
    DarkPlan p = {w, fps, 0, {w == 320 ? 276 : 508}, 0};  // where automatic exposure stops
    // These have a sliding part, see DarkMaps. The steps between have no divisor in common with a frame's 510 lines, else rows
    // would fall into groups that say nothing about each other.
    if (w == 640 && fps >= 60) p.exposures = {508, 401, 243, 96};
    const int seconds = alone ? 30 : p.exposures.size() > 1 ? 30 : 15;
    p.frames = (std::min)(2400, (std::max)(256, fps * seconds)) / (int)p.exposures.size();
    p.seconds = (2 * kLevel + p.frames * p.exposures.size()) / Camera::exactRate(w, fps);
    return p;
}

double darkSeconds(const DarkModes &modes) {
    double s = 0;
    for (auto [w, f] : modes) s += darkPlan(w, f, modes.size() == 1).seconds + 1;  // the starts
    return s;
}

int captureDark(Camera &cam, const DarkModes &modes, const std::function<bool(const DarkProgress &)> &progress, bool bias) {
    if (cam.camera().empty()) cam.recognise();
    std::vector<DarkPlan> plans;
    double total = 0, gone = 0;  // seconds
    for (auto [mw, mf] : modes) {
        DarkPlan p = darkPlan(mw, mf, modes.size() == 1);
        if (bias) p.frames = (std::min)(400, (std::max)(64, mf * 4)), p.exposures = {1, 5};
        total += (bias ? p.frames * 1.25 : 2 * kLevel + p.frames * p.exposures.size()) / (double)mf;
        plans.push_back(p);
    }
    const Settings keep = cam.settings();
    Settings s = keep;
    s.autoExposure = 1, s.antiFlicker = kFlicker50, s.lowLatency = 0, s.whiteBalance = kWbManual;  // exposure and gain by setAuto, to the line
    s.red = s.green = s.blue = 128, s.darkFrame = 0;  // raw frames as they come
    int done = 0, result = kDarkDone;
    std::vector<uint32_t> acc;
    std::vector<float> mean;
    double black[4];  // per Bayer position
    // Averages frames into `mean` (Q6) and `black`; false: stopped or failed, with `result` set.
    auto average = [&](int gain, int lines, int want) {
        const int w = cam.width(), np = w * cam.height();
        Camera::AutoValues v;
        v.lines = lines, v.gain = !gain ? 0 : cam.mostStep() == Camera::kFastMostStep ? 0x70 : 0xFF;
        cam.setAuto(v);
        acc.assign(np, 0);
        int64_t q;
        int n = 0;
        const int ask = (std::max)(1, cam.fps() / 8);  // Stop is heard within an eighth of a second, or a frame
        for (int i = -8; i < want; i++) {  // the new values take a frame or two
            if (i % ask == 0 && !progress({(std::min)(99, (int)(gone * 100 / total)), w, cam.fps(), done + 1, (int)plans.size()})) { result = kDarkStopped; return false; }
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b && cam.dead()) break;  // unplugged
            if (i < 0) continue;
            gone += 1.0 / cam.fps();
            if (!b) continue;
            for (int p = 0; p < np; p++) acc[p] += (std::min)(Camera::linear(b[p]), (int16_t)16383);
            n++;
        }
        if (n < want / 2) { result = kDarkFailed; return false; }
        mean.resize(np);
        std::fill(black, black + 4, 0.0);
        for (int p = 0; p < np; p++) {
            mean[p] = (float)acc[p] / n;
            black[(p / w & 1) * 2 + (p & 1)] += mean[p] * 4.0 / np;
        }
        return true;
    };
    // Everything saved is as at the highest step, also where the sensor doesn't go that far.
    auto up = [&] { return gainOf(Camera::kMostStep) / gainOf(cam.mostStep()); };
    for (const DarkPlan &pl : plans) {
        if (bias) {
            cam.darkCapture = Camera::kBlackCapture;
            cam.setSettings(s);
            if (!cam.start(pl.w, pl.fps)) { result = kDarkFailed; break; }
            DarkMaps m;
            m.camera = cam.camera(), m.w = cam.width(), m.h = cam.height(), m.fps = cam.fps(), m.bias = true;
            std::fill_n(m.black[0], 4, Camera::kFlatBlack), std::fill_n(m.black[1], 4, Camera::flatBlackHigh(m.w, m.fps));
            std::vector<float> part[3];
            for (int k = 0; k < 3 && average(63, pl.exposures[k / 2], k < 2 ? pl.frames / 2 : pl.frames / 4); k++) part[k] = mean;
            if (result != kDarkDone) break;
            // At 640 x 480 from 75 fps up the pixels' pattern moves with the exposure, so one row's says little about a longer one.
            if (!biasMap(part[0], part[1], part[2], m.w == 320 || m.fps < 75, m)) { result = kDarkTooBright; break; }
            for (int16_t &v : m.fixed) v = (int16_t)lround((std::min)((std::max)(v * up(), -16383.0), 16383.0));
            if (!saveDark(m)) { result = kDarkFailed; break; }
            done++;
            continue;
        }
        cam.darkCapture = Camera::kBlackTarget;
        cam.setSettings(s);
        if (!cam.start(pl.w, pl.fps)) { result = kDarkFailed; break; }
        DarkMaps m;
        m.camera = cam.camera(), m.w = cam.width(), m.h = cam.height(), m.fps = cam.fps();
        const int np = m.w * m.h;
        for (int k = 0; k < 2 && result == kDarkDone; k++) {
            if (!average(k ? 63 : 0, pl.exposures[0], kLevel)) break;
            for (double &b : black) b -= cam.blackRaise();
            const double over = k ? (gainOf(Camera::kMostStep) - 1) / (gainOf(cam.mostStep()) - 1) : 1;
            for (int c = 0; c < 4; c++) m.black[k][c] = (int16_t)lround(k ? m.black[0][c] + (black[c] - m.black[0][c]) * over : black[c]);
            if (k == 0) {  // with the lens covered, gain 0 is about 18 everywhere, and no hot pixels show
                int bright = 0;
                for (float v : mean) bright += v > 25 * 64 + cam.blackRaise();
                if (bright > np / 100) result = kDarkTooBright;
                else if (!std::all_of(m.black[0], m.black[0] + 4, darkFits)) result = kDarkFailed;
            }
        }
        if (result != kDarkDone) break;
        cam.darkCapture = Camera::kBlackCapture;
        if (!cam.start(pl.w, pl.fps)) { result = kDarkFailed; break; }
        std::vector<std::vector<float>> maps;
        for (int e : pl.exposures) {
            if (!average(63, e, pl.frames)) break;
            for (int p = 0; p < np; p++) mean[p] = (float)((mean[p] - black[(p / m.w & 1) * 2 + (p & 1)]) * up());
            maps.push_back(mean);
        }
        if (result != kDarkDone) break;
        splitDark(maps, pl.exposures, cam.frameLines(), m);
        if (!saveDark(m)) { result = kDarkFailed; break; }
        done++;
    }
    cam.stop();
    cam.darkCapture = 0;
    cam.setSettings(keep);
    return result;
}

double pixelMap(const std::vector<std::vector<float>> &means, std::vector<int8_t> &map) {
    const int w = 640, h = 480, n = w * h, K = (int)means.size();
    std::vector<std::vector<float>> own(K, std::vector<float>(n)), light(K, std::vector<float>(n));
    double alike = 0;
    for (int k = 0; k < K; k++) {
        std::vector<float> &o = own[k];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {  // against the 5 x 5 of its colour around it
                float sum = 0;
                int m = 0;
                for (int v = (std::max)(y & 1, y - 4); v < h && v <= y + 4; v += 2)
                    for (int u = (std::max)(x & 1, x - 4); u < w && u <= x + 4; u += 2) sum += means[k][(size_t)v * w + u], m++;
                const float p = means[k][(size_t)y * w + x];
                o[(size_t)y * w + x] = p - (sum - p) / (m - 1), light[k][(size_t)y * w + x] = sum / m - 16;
            }
        for (int y = 0; y < h; y++)  // whole rows are the screen's flicker
            for (int c = 0; c < 2; c++) {
                double sum = 0;
                for (int x = c; x < w; x += 2) sum += o[(size_t)y * w + x];
                for (int x = c; x < w; x += 2) o[(size_t)y * w + x] -= (float)(sum / (w / 2));
            }
        double all = 0, beside = 0;
        for (int y = 0; y < h - 1; y++)
            for (int x = 0; x < w - 1; x++) {
                auto at = [&](int i) { return (std::min)((std::max)(o[i], -2.f), 2.f); };  // a few specks shouldn't decide it
                const int i = y * w + x;
                all += at(i) * at(i), beside += at(i) * (at(i + 1) + at(i + w)) / 2;
            }
        alike = beside / (std::max)(all, 1e-9);
    }
    map.resize((size_t)kPixelLevels * n);
    for (int i = 0; i < n; i++)
        for (int l = 0; l < kPixelLevels; l++) {
            const float want = kPixelLight[l];
            int k = 0;
            while (k < K && light[k][i] < want) k++;  // the first that has as much
            double v;
            if (k == K) v = own[K - 1][i];
            else if (k == 0) v = own[0][i] * want / light[0][i];  // nothing without light
            else {
                const double a = (std::max)(light[k - 1][i], 0.05f), b = light[k][i], f = log(want / a) / log(b / a);
                v = own[k - 1][i] * (1 - f) + own[k][i] * f;
            }
            map[(size_t)l * n + i] = (int8_t)lround((std::min)((std::max)(v * 32, -127.0), 127.0));
        }
    return alike;
}

int capturePixels(Camera &cam, const std::function<bool(const DarkProgress &)> &progress) {
    if (cam.camera().empty()) cam.recognise();
    const int w = 640, n = w * 480;
    const Settings keep = cam.settings();
    Settings s;
    s.autoExposure = 0, s.gain = kPixelStep, s.antiFlicker = 0, s.keepBright = s.hdr = s.lowLatency = 0, s.whiteBalance = kWbManual, s.red = s.green = s.blue = 128, s.darkFrame = 1;
    cam.evens = false, cam.darkCapture = 0;
    int result = kDarkDone;
    double gone = 0, total = 60;  // seconds, more or less
    std::vector<float> mean(n);
    auto average = [&](int fps, int lines, int frames, bool quick) {  // the light, or -1 with `result` set
        s.exposure = lines;
        cam.setSettings(s);
        if (!cam.start(w, fps)) { result = kDarkFailed; return -1.0; }
        std::vector<uint32_t> acc(n);
        double part[4] = {};
        int count[4] = {};
        int64_t q;
        for (int i = -20; i < frames; i++, gone += 1.0 / fps) {
            if (i % (std::max)(1, fps / 8) == 0 && !progress({(std::min)(99, (int)(gone * 100 / total)), w, fps, 1, 1})) { result = kDarkStopped; return -1.0; }
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b && cam.dead()) break;
            if (!b || i < 0) continue;
            uint64_t sum = 0;
            for (int p = 0; p < n; p++) { const int v = (std::min)(Camera::linear(b[p]), (int16_t)16383); acc[p] += v, sum += v; }
            part[i * 4 / frames] += sum / 64.0 / n - 16, count[i * 4 / frames]++;
        }
        cam.stop();
        const int all = count[0] + count[1] + count[2] + count[3];
        if (all < frames / 2 || !count[0] || !count[1] || !count[2] || !count[3]) { result = kDarkFailed; return -1.0; }
        double light = 0, lo = 1e9, hi = -1e9;
        for (int k = 0; k < 4; k++) { const double v = part[k] / count[k]; light += v / 4, lo = (std::min)(lo, v), hi = (std::max)(hi, v); }
        if (!quick && hi - lo > 0.1 * hi + 0.3) { result = kDarkUnsteady; return -1.0; }
        for (int p = 0; p < n; p++) mean[p] = (float)acc[p] / all / 64;
        return light;
    };
    std::vector<std::vector<float>> means;
    double each = average(60, 100, 16, true) / 100;  // light per row at 60 fps
    // Too bright: under 150 rows for a light of 9.6 what leaks into the pixels without any exposure would count.
    if (result == kDarkDone && each > 9.6 / 150) result = kDarkTooBright;
    if (result == kDarkDone && each * 508 * 2 < 9) result = kDarkTooDark;
    if (result == kDarkDone) {
        // shortcut: 60 and 30 fps only. Where the sensor's own divider is 3 or more (15, 33, 40 and 320 x 240 up to 100 fps) its pixels answer light
        // differently, and this takes less away; a second calibration at 40 fps when someone needs those.
        struct Step { int fps, lines, frames; };
        std::vector<Step> steps;
        total = gone;
        for (float light : kPixelLight) {
            Step t = {60, (int)lround(light / each), 480};
            if (t.lines > 508) t = {30, (std::min)((int)lround(light / each / 2), 508), 420};
            if (!steps.empty() && t.fps == steps.back().fps && t.lines == steps.back().lines) break;  // no more to be had
            steps.push_back(t), total += (t.frames + 40.0) / t.fps;
        }
        for (const Step &t : steps) {
            average(t.fps, t.lines, t.frames, false);
            if (result != kDarkDone) break;
            means.push_back(mean);
        }
    }
    cam.stop();
    cam.evens = true;
    cam.setSettings(keep);
    if (result != kDarkDone) return result;
    std::vector<int8_t> map;
    if (pixelMap(means, map) > 0.15) return kDarkUneven;  // 0 on a phone, 0.47 in a room
    return savePixels(cam.camera(), map) ? kDarkDone : kDarkFailed;
}

RawStats rawStats(const uint8_t *bayer, int w, int h, const uint8_t (*lift)[4096]) {
    uint8_t one[3][4096];
    if (!lift) { for (auto &l : one) Processor::liftCurve(1, l); lift = one; }
    RawStats st = {};
    double ySum = 0, dim = 0, wSum = 0, clip = 0, both = 0, n = 0, lr = 0, lb = 0, cw = 0;
    int tops[256] = {}, of[3][256] = {};
    for (int y = 0; y + 1 < h; y += 8)
        for (int x = 0; x + 1 < w; x += 8) {  // GRBG quads
            const uint8_t *p = bayer + (size_t)y * w + x, *q = p + w;
            int g1 = p[0], r = p[1], b = q[0], g2 = q[1];
            if (x && x + 4 < w) g1 = Processor::lone(p), r = Processor::lone(p + 1), b = Processor::lone(q), g2 = Processor::lone(q + 1);
            int top = r > b ? r : b;
            top = g1 > top ? g1 : top, top = g2 > top ? g2 : top;
            const bool blown = top >= 250;
            clip += blown, tops[top]++, both += (g1 >= 250 || g2 >= 250) + (r >= 250) + (b >= 250) >= 2;
            of[0][(std::max)(g1, g2)]++, of[1][r]++, of[2][b]++;
            g1 = lift[0][g1 << 4], r = lift[1][r << 4], b = lift[2][b << 4], g2 = lift[0][g2 << 4], top = (std::max)((std::max)(g1, g2), (std::max)(r, b));
            bool mid = x > w / 4 && x < w * 3 / 4 && y > h / 4 && y < h * 3 / 4;
            double wt = mid ? 2 : 1, Y = (r + g1 + g2 + b) / 4.0;
            ySum += Y * wt, dim += (std::min)(Y, 128.0) * wt, wSum += wt, n++;
            double G = (g1 + g2) / 2.0 - kBlack, R = r - kBlack, B = b - kBlack;
            if (blown || top >= 245 || G < 12 || R < 3 || B < 3) continue;
            double a = log(R / G), c = log(B / G);
            double k = G / 255 / (1 + (a * a + c * c) / 0.12);  // near-grey and bright parts count most
            lr += a * k, lb += c * k, cw += k;
        }
    st = {wSum ? ySum / wSum : 0, n ? clip / n : 0, cw ? lr / cw : 0, cw ? lb / cw : 0, 255, 255, n ? both / n : 0, {255, 255, 255}, wSum ? dim / wSum : 0};
    double sum = 0;
    for (int c = 255; c >= 0; c--) sum += tops[c], st.over[c] = (float)(sum / (std::max)(n, 1.0));
    for (double over = tops[255]; st.peak > 0 && over <= n * 0.0005;) over += tops[--st.peak];
    for (double over = tops[255]; st.top > 0 && over <= n * 0.002;) over += tops[--st.top];
    for (int c = 0; c < 3; c++) for (double over = of[c][255]; st.peaks[c] > 0 && over <= n * 0.0005;) over += of[c][--st.peaks[c]];
    return st;
}

// One odd frame (a flash, a hand, a frame between two settings) moves nothing; the third in a row is believed, all at once.
bool AutoControl::Wanted::see(double says, double noise, double t) {
    const double kJerk = 2e-8;  // how much the change itself changes; more follows clouds faster and noise too
    is += rate * t;
    a += t * (2 * b + t * c) + kJerk * t * t * t / 3, b += t * c + kJerk * t * t / 2, c += kJerk * t;
    const double off = says - is;
    if (fabs(off) > 0.25 && a < 0.005) {
        if (++odd < 3) return false;
        is = says, rate = 0, a = noise + 0.01, b = 0, c = 1e-6, odd = 0;
        return true;
    }
    odd = 0;
    const double s = a + noise, k = a / s, m = b / s;
    is += k * off, rate += m * off;
    c -= m * b, b -= k * b, a -= k * a;
    return true;
}

double Motion::frame(const uint8_t *bayer, int w, int h, int made) {
    const int c = w / kW;
    std::vector<uint8_t> now(kW * kH), was(std::move(was_));
    for (int y = 0; y < kH; y++) for (int x = 0; x < kW; x++) {  // green, 8 to 32 pixels
        int sum = 0;
        for (int r = 0; r < c; r++) for (const uint8_t *p = bayer + (size_t)(y * c + r) * w + x * c + (r & 1), *end = p + c; p < end; p += 2) sum += *p;
        now[y * kW + x] = (uint8_t)(sum * 2 / (c * c));
    }
    // Only the pattern counts: a screen or a lamp's bands change the brightness of a place without anything moving.
    const std::vector<uint8_t> is(now);
    for (int y = 0; y < kH; y++) {
        const int y0 = (std::max)(y - 4, 0), y1 = (std::min)(y + 4, kH - 1);
        int column[kW] = {}, sum = 0, from = 0, to = -1;
        for (int r = y0; r <= y1; r++) for (int x = 0; x < kW; x++) column[x] += is[r * kW + x];
        for (int x = 0; x < kW; x++) {
            while (to < (std::min)(x + 4, kW - 1)) sum += column[++to];
            while (from < x - 4) sum -= column[from++];
            now[y * kW + x] = (uint8_t)(std::min)((std::max)(128 + is[y * kW + x] - sum / ((to - from + 1) * (y1 - y0 + 1)), 0), 255);
        }
    }
    const bool same = made == made_ && (int)was.size() == kW * kH && h == kH * c;
    was_ = now, made_ = made;
    if (!same) return -1;
    int votes[2 * kFar + 3][2 * kFar + 3] = {};  // windows that moved so; with an empty edge
    for (int y = 0; y + 6 <= kH; y += 3) for (int x = 0; x + 8 <= kW; x += 4) {
        auto off = [&](int dx, int dy) {  // how badly this window fits what was dx, dy away
            __m128i s = _mm_setzero_si128();
            for (int r = 0; r < 6; r++) s = _mm_add_epi32(s, _mm_sad_epu8(_mm_loadl_epi64((const __m128i *)&now[(y + r) * kW + x]), _mm_loadl_epi64((const __m128i *)&was[(y + r + dy) * kW + x + dx])));
            return _mm_cvtsi128_si32(s);
        };
        const int here = off(0, 0);
        if (here < 2 * 48) continue;  // under 2 codes: noise
        int best = here, bx = 0, by = 0;
        for (int dy = (std::max)(-kFar, -y); dy <= kFar && y + dy + 6 <= kH; dy++) for (int dx = (std::max)(-kFar, -x); dx <= kFar && x + dx + 8 <= kW; dx++)
            if (const int o = off(dx, dy) + 6 * (abs(dx) + abs(dy)); o < best)  // the nearest of places that fit alike
                best = o, bx = dx, by = dy;
        if (best * 2 > here) continue;
        votes[by + kFar + 1][bx + kFar + 1]++;
    }
    double fast = 0;  // the fastest that several windows agree on: what only flickers finds places that fit too, but all over
    for (int y = 1; y <= 2 * kFar + 1; y++) for (int x = 1; x <= 2 * kFar + 1; x++) {
        int n = 0;
        for (int r = -1; r <= 1; r++) for (int c = -1; c <= 1; c++) n += votes[y + r][x + c];
        if (votes[y][x] && n >= kAgree) fast = (std::max)(fast, sqrt((double)((x - kFar - 1) * (x - kFar - 1) + (y - kFar - 1) * (y - kFar - 1))));
    }
    return fast;
}

bool AutoControl::helps(const RawStats &st, double had, double times, bool on) {
    auto share = [&](double light) {  // of the picture that is at least so bright, in a frame of the right brightness
        return (double)st.over[(std::min)((int)lround(Camera::encodedAt((Processor::blackIn + (Camera::linear(250) - Processor::blackIn) * (std::min)(light * had, 1.0)) / 64)), 250)];
    };
    return times < 1.05 || share(1 / times) <= share(1) * (on ? kHelpsStill : kHelps);
}

// Low latency: at most 2 ms of exposure (a picture is on average half its exposure old), the rest is gain.
double AutoControl::mostLines(int lines, int fps, const Settings &s) {
    return s.lowLatency ? fmin(lines - 2, fmax(2, lines * fps * 0.002)) : lines - 2;
}

void AutoControl::divide(Camera::AutoValues &v, double total, double most, int w, int fps, int lines, double maxLines, const Settings &s) {
    const int hz = mainsHz(s);
    const double period = hz ? lines * Camera::exactRate(w, fps) / (2.0 * hz) : 0, t = fmin(total, most);  // lines per light cycle
    double l = t < maxLines ? t : maxLines;
    bool whole = false;
    if (period >= 1 && t >= period) {
        // Whole cycles. 3 lines of slack: at 50, 25, 20, 10 fps the frame is exactly whole cycles but the
        // exposure stops 2 lines short; that leaves 0.4 % of the light's flicker, which beats losing a cycle.
        const double n = floor((l + 3) / period), any = fmin(n * period, maxLines), even = fmin(floor(n / 2) * 2 * period, maxLines);
        // An even number (20, 40 ms at 50 Hz) as long as the sensor's gain can make up for it: a tube's light also has a part
        // that repeats only every second cycle (measured 23 December: 8 % at 50 Hz next to 28 % at 100 Hz).
        if (n >= 2 && t <= even * kMostGain) l = even, whole = true;
        // In dimmer light every cycle counts, and with bands removed in software also the part of one. That way
        // is second best: one correction for the whole picture, but lamps flicker by different amounts, not in step.
        else if (any >= 1 && (t <= any * kMostGain || !bandPeriod(s, w, fps) || any >= 0.9 * l)) l = any, whole = true;
    }
    // Only values the sliders have, so that going over to manual changes nothing.
    v.lines = whole ? (int)lround(l) : (int)l;
    int gain = stepOf(fmin(fmax(t / v.lines, 1), kMostGain));
    if (gain > 0 && gainOf(gain) > t / v.lines * 1.02) gain--;  // blown-out areas set t: not over it
    const int lift = (int)lround(fmin(total / (v.lines * gainOf(gain)), kMostLift) * 100);
    v.lift = lift > 102 ? lift / 100.0f : 1;
    static const int range[] = {0x00, 0x10, 0x30};  // the gain register: each of these bits doubles, the low four add 1/16 steps
    v.gain = range[gain >> 4] | (gain & 15);
}

void AutoControl::resume(Camera &cam, const Settings &s, const Kept &k, int w, int fps) {
    *this = AutoControl();
    const int lines = w == 320 ? 278 : 510;
    rate_ = lines * Camera::exactRate(w, fps);
    Camera::AutoValues v;
    if (s.autoExposure && k.light > 0) {
        const double maxLines = mostLines(lines, fps, s);
        most_ = fmin(fmax(k.most * rate_, 2), maxLines * kMostGain), exposure_ = fmin(fmax(k.light * rate_, 2), most_ * kMostLift), extra_ = k.extra;
        v.less = fps <= kSlow && maxLines > 1.5 * exposure_ ? 0 : k.less;  // they may not help here, see helps()
        divide(v, exposure_ * extra_, most_, w, fps, lines, maxLines, s);
    }
    double rgb[3] = {k.red, k.green, k.blue};
    if (s.whiteBalance == kWbKelvin) kelvinGains(s.kelvin, rgb);
    else if (s.whiteBalance == kWbAuto && k.green > 0) r_ = k.red, g_ = k.green, b_ = k.blue;
    if (s.whiteBalance != kWbManual && rgb[1] > 0) v.red = (int)lround(rgb[0]), v.green = (int)lround(rgb[1]), v.blue = (int)lround(rgb[2]);
    sent_ = v, cam.setAuto(v);  // also when nothing is known: it may have another camera's
}

void AutoControl::keep(Kept &k) const {
    if (rate_ > 0 && known_ && wanted_.a < 1) k.light = exposure_ / rate_, k.extra = extra_, k.most = most_ / rate_, k.less = sent_.less;
    if (rate_ > 0 && sent_.red > 0) k.red = r_, k.green = g_, k.blue = b_;
}

void AutoControl::frame(const uint8_t *bayer, int w, int h, int fps, Camera &cam, const Settings &s, const Camera::Live *made) {
    bool ae = s.autoExposure != 0, awb = s.whiteBalance == kWbAuto, kel = s.whiteBalance == kWbKelvin;
    if (!ae && !awb && !kel) return;
    const bool looks = ae && s.quick && !s.lowLatency;
    if (++tick_ < 3 && !looks) return;
    const Camera::Live l = made ? *made : cam.live();
    if (looks) {
        // A smear of about 7 pixels is where a shorter exposure's grain begins to be the lesser evil, in good light (calculated from both
        // cameras' noise, 31 December: half the exposure 1.45 times, a quarter 2.4 times as much). Only as far as the sensor's gain makes up
        // for it: beyond, and in dim light, the grain is worse than the smear. Two or four times, as each new gain makes black be learnt anew.
        // Not while two exposures take turns: the long one can only be a whole frame (Camera::plan).
        const double cells = l.turn ? 0 : motion_.frame(bayer, w, h, l.exposure << 8 | l.gain), most = mostLines(cam.frameLines(), fps, s), light = exposure_ * extra_;
        const double smear = cells * fmin(light, most) / cam.frameLines() * 8;  // in pixels of 640 x 480, with the usual exposure
        int to = smear > 14 ? 4 : smear > 7 ? 2 : 1;
        while (to > 1 && fmin(light, most_) * to > fmin(light, most) * kMostGain * 1.02) to /= 2;
        if (l.turn) quick_ = 1;
        else if (cells >= 0 && to >= quick_) quick_ = to, still_ = 0;
        else if (++still_ > fps * 3 / 2) quick_ = to, still_ = 0;
        if (tick_ < 3) return;
    } else quick_ = 1;
    // The camera knows what each frame was made with, so also one from before the last change tells how much light the scene asks for.
    if (ae && sent_.lines >= 0 && !known_) {
        if (l.exposure != sent_.lines && tick_ < 30) return;
        known_ = l.exposure == sent_.lines;
    }
    const double made_ = ae && known_ ? l.exposure * gainOf(l.gain) * l.lift : exposure_ * extra_;  // its light, as exposure_ has it
    // Of two exposures the darker one shows how bright the brightest parts are. The rest is better judged by the long one, unless that has
    // much more light than the picture is to have: it is less noisy, and black being a little off counts several times in the darker one.
    const bool isLong = l.turn == Camera::kLong;
    const auto light = [](int code) { return fmax(Camera::linear((uint8_t)code) - Processor::blackIn, 1); };
    const double reserve = l.reserve, lift = (ae ? (known_ ? l.lift : sent_.lift) / extra_ : 1) * reserve / l.light;
    if (Look &look = look_[isLong]; look.lift != lift || look.red != l.redTimes || look.blue != l.blueTimes) {
        look.lift = lift, look.red = l.redTimes, look.blue = l.blueTimes;
        const double by[3] = {lift, lift * l.redTimes, lift * l.blueTimes};
        for (int k = 0; k < 3; k++) {
            if (by[k] >= 1) Processor::liftCurve(by[k], look.lut[k]);
            else for (int c = 0; c < 256; c++)  // as it would be without the extra light
                look.lut[k][c << 4] = (uint8_t)lround(Camera::encodedAt((kBlackOut + (16384.0 - kBlackOut) / (16384 - Processor::blackIn) * light(c) * by[k]) / 64));
        }
    }
    RawStats st = rawStats(bayer, w, h, look_[isLong].lut);
    // Where two exposures have room for a window it isn't to make the room dark; and the same while one is enough, or going from one to
    // the other changes what is wanted.
    if (Camera::takesTurns(s, fps)) st.y = st.dim;
    const double target = 96;  // mean raw level, about what the sensor's own AEC aims for
    const double off = log(target / fmax(st.y, 4));
    double wants = log(fmax(made_, 1) / extra_) + 1.7 * off;  // the codes grow with about the light to the power 0.6
    if (isLong) { long_ = st, longLight_ = l.light, longWants_ = wants, haveLong_ = true; return; }
    // Never by the darker one alone because the long one before it was dropped or came too soon: in dim light it can say 1.5 times as much
    // light as there is, and at 120 fps the exposure went down and up again for as long as pictures were dropped (30 December).
    if (l.turn == Camera::kShort && !haveLong_ && tick_ < 12) return;
    // Up to 3.5 times too much light the long one has room for what `dim` tells apart. The two differ by up to 7 %, so it goes over
    // from one to the other little by little, or the exposure would jump to and fro at the border (28 December).
    if (const double part = haveLong_ && l.turn == Camera::kShort ? fmin(fmax(3.5 - longLight_, 0), 1) : 0; part > 0)
        wants += (longWants_ - wants) * part, st.logR += (long_.logR - st.logR) * part, st.logB += (long_.logB - st.logB) * part;
    haveLong_ = false;
    const int passed = tick_;
    tick_ = 0;
    Camera::AutoValues v = sent_;
    if (ae) {
        const int lines = cam.frameLines();
        if (exposure_ <= 0) exposure_ = lines / 2.0 * 2;  // start: half a frame at 2x gain
        const double maxLines = mostLines(lines, fps, s);
        // Over 4x the sensor's gain only lifts the picture: signal to noise gets no better (4x against 16x: 0-2 %; 2x is 5-9 %
        // worse, measured 23 December), and each doubling halves the light that is just not blown out. So the rest is the
        // Processor's lift. Blown-out areas (a lamp or window in view) take the sensor further down, and the lift makes up for it
        // too: above 6 % of the picture; between 2 and 6 % hold, so that it doesn't swing.
        const double was = most_ = most_ > 0 ? fmin(most_, maxLines * kMostGain) : maxLines * kMostGain;
        // While two exposures, or two further apart, have room for them, it isn't needed.
        const bool room = Camera::takesTurns(s, fps) && v.less < 8 && (l.turn || !v.less) && !vain_;
        blown_ = st.clipped > 0.06 && !room ? blown_ + 1 : 0;
        if (blown_ > 2) most_ = fmax(2, fmin(most_, exposure_) * 0.9);
        else if (st.clipped < 0.02) most_ = fmin(maxLines * kMostGain, most_ * 1.05);
        // Noise 2 %; far from the target the measure is a rough one. It takes some 4 frames until a change shows, so aim for then.
        bool large = sent_.lines < 0, sure = known_ && wanted_.see(wants, 0.0004 + 0.09 * off * off, passed);
        const double miss = sure ? wanted_.is + 4 * wanted_.rate - log(exposure_) : 0;
        large |= fabs(miss) > 0.3;
        gliding_ = !large && (fabs(miss) > 0.06 || (gliding_ && (!sure || fabs(miss) > 0.01)));
        const bool step = large || gliding_ || (most_ != was && fmin(most_, was) < exposure_) || sent_.lines < 0 || sent_.lines > maxLines + 1;  // < 0: the sensor's own start values are unknown
        if (step) {
            const double most = large ? log(2) : gliding_ ? 0.02 : 0;
            exposure_ *= exp(fmin(fmax(large ? miss : miss / 2, -most), most));
            exposure_ = fmin(fmax(exposure_, 2), most_ * kMostLift);
        }
        // The target leaves room over the brightest parts in most scenes. That room is less light than there could be, so more noise, and
        // a dull picture. So up to where the brightest parts come close to white, but at most 2x (or a grey wall would turn white).
        const double kMostExtra = 2, had = extra_;
        if (known_) full_.see(log(l.exposure * gainOf(l.gain) * light(246) / light(st.top)), 0.001, passed);
        double more = known_ ? exp(full_.is) / exposure_ : 1;
        if (fabs(more / extra_ - 1) < 0.08) more = extra_;  // close enough: hold
        // Two exposures only where something is brighter than white: else one has less noise, and no stripes (up to 0.5 codes of the
        // sensor's at 120 fps). The long one has all the light there is, so no more than that.
        if (Camera::takesTurns(s, fps)) {
            const bool on = l.turn == Camera::kShort, help = fps > kSlow || helps(st, l.exposure * gainOf(l.gain) * l.light / exposure_, maxLines / exposure_, on);
            vain_ = !help;
            // How much darker the darker one is: as little as shows the brightest parts. More gain than 1x is given up freely, and up to
            // kHdrLess the exposure too; from there on it has to be worth the noise, so more than a small lamp, and with more than one colour
            // blown out, as one of three can be made up (Processor::rebuild).
            static const int kSteps[] = {2, 3, 4, 6, 8};
            int at = 0, to = v.less;
            while (at < 4 && kSteps[at] < v.less) at++;
            if (!help) to = 0;
            else if (!on) { if (!v.less && st.peak >= 250 && extra_ < 1.05) to = Camera::kHdrLess; }
            else if (st.peak >= 250) {
                if (at < 4 && l.light * v.less < 1.4 && (l.own > 1 || v.less < Camera::kHdrLess || st.both > 0.005)) to = kSteps[at + 1];
            } else if (const double there = fmax(light(st.peaks[0]), fmax(light(st.peaks[1]) * l.redTimes, light(st.peaks[2]) * l.blueTimes)) / l.light; there < 0.85 * light(250)) {
                // Unless the long one burns out with hardly more light than one exposure would have: at 120 fps some pixels do from a
                // tenth less light, and it went on and off for ever.
                if (long_.peak < 250 || longLight_ > 1.3) to = 0;
            }
            else if (at > 0 && there < 0.75 * light(250) * kSteps[at - 1]) to = kSteps[at - 1];
            if ((to > v.less) != up_) calm_ = 0, up_ = !up_;
            calm_ = to != v.less ? calm_ + 1 : 0;
            if (calm_ >= (up_ ? 3 : (std::min)((std::max)(fps / 3, 3), 20))) v.less = to, calm_ = 0;
            if (v.less) more = 1;
        }
        const double goal = fmax(fmin(exposure_ * fmin(more, kMostExtra), most_) / exposure_, 1);  // the sensor's, not only lifted
        if (known_) extra_ = fmin(fmax(goal, extra_ * 0.95), extra_ * 1.02);
        if (step || extra_ != had || quick_ != wasQuick_) {
            double longest = maxLines;
            if (quick_ > 1) {
                longest = fmin(exposure_ * extra_, maxLines) / quick_;
                // Whole cycles of the light if they are nearly as short, or if the bands of a part of one would stay.
                if (const int hz = mainsHz(s)) if (const double cycle = lines * Camera::exactRate(w, fps) / (2.0 * hz); longest < cycle && (longest > 0.7 * cycle || !bandPeriod(s, w, fps))) longest = fmin(cycle, maxLines);
            }
            divide(v, exposure_ * extra_, most_, w, fps, lines, longest, s), wasQuick_ = quick_;
        }
    }
    if (awb) {
        // What gains each frame was made with is known, so it tells the gains the scene asks for, whenever it was taken; a Kalman filter makes the
        // best of them. Corrected from where the error is surely over 1 % (until December 30: 3 %, which left a tint that depended on where it
        // came from), and then to the end. The codes grow with about the light to the power 0.6. Time in 60ths of a second.
        const double t = passed * 60.0 / fps, was = l.green > 0 ? l.green : g_, slow = 50.0 / (std::max)(s.wbSpeed, 1);
        const double red = log((l.green > 0 ? l.red : r_) / was), blue = log((l.green > 0 ? l.blue : b_) / was);
        auto noise = [&](double err) { return 0.0001 * slow * slow + 0.03 * err * err; };
        wantsRed_.see(red - kColourBy * st.logR, noise(st.logR), t), wantsBlue_.see(blue - kColourBy * st.logB, noise(st.logB), t);
        const double lr = wantsRed_.is - log(r_ / g_), lb = wantsBlue_.is - log(b_ / g_), sure = sqrt((std::max)(wantsRed_.a, wantsBlue_.a));
        const double err = fmax(fabs(lr), fabs(lb));
        wbMoving_ = err > 0.01 + sure || (wbMoving_ && err > 0.003);
        if (wbMoving_ || sent_.red < 0) {  // < 0: the sensor starts with gains of its own, which the dark correction doesn't know
            const double step = 1 - pow(0.9 - 0.4 * s.wbSpeed / 100, t / 3);  // share of the error corrected per update
            r_ *= exp(step * lr), b_ *= exp(step * lb);
            r_ = fmin(fmax(r_, g_ * 0.25), g_ * 4), b_ = fmin(fmax(b_, g_ * 0.25), g_ * 4);
            double sc = fmin(128 / g_, fmin(255 / r_, Camera::kMaxBlue / b_));  // green near 128, none over its limit
            r_ *= sc, g_ *= sc, b_ *= sc;
            v.red = (int)lround(r_), v.green = (int)lround(g_), v.blue = (int)lround(b_);
        }
    }
    if (kel) {
        double k[3];
        kelvinGains(s.kelvin, k);
        v.red = (int)lround(k[0]), v.green = (int)lround(k[1]), v.blue = (int)lround(k[2]);
    }
    if (memcmp(&v, &sent_, sizeof v)) sent_ = v, cam.setAuto(v);
}

} // namespace ps3eye
