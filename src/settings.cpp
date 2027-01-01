#include "settings.h"
#include <math.h>
#include <string>
#include <algorithm>
#include <numeric>
#include "shading-default.h"
#include "usb.h"
#include <cfgmgr32.h>
#include <compressapi.h>
#include <map>
#include <mutex>
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "cabinet.lib")

namespace ps3eye {

static const wchar_t kKey[] = L"Software\\PS3 Eye Camera";
static const REGSAM kView = KEY_WOW64_64KEY;  // one HKLM copy for 32- and 64-bit apps (HKCU\Software is shared anyway)

// Frame Server runs the media source under a service account, whose HKCU and %LOCALAPPDATA% are not the user's.
// There everything is read from a shared copy, HKLM\SOFTWARE\PS3 Eye Camera and %ProgramData%\PS3 Eye Camera\dark,
// which install-driver.ps1 -FrameServer creates (writable by Users) and every save in the user's apps updates.
static bool shared() {
    static const bool v = [] {
        if (GetEnvironmentVariableW(L"PS3EYE_SHARED", nullptr, 0)) return true;  // test setting
        HANDLE t;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
        alignas(8) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD cb;
        bool r = GetTokenInformation(t, TokenUser, buf, sizeof buf, &cb);
        PSID sid = r ? ((TOKEN_USER *)buf)->User.Sid : nullptr;
        r = r && (IsWellKnownSid(sid, WinLocalServiceSid) || IsWellKnownSid(sid, WinLocalSystemSid) ||
                  IsWellKnownSid(sid, WinNetworkServiceSid));
        CloseHandle(t);
        return r;
    }();
    return v;
}

static HKEY root() { return shared() ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER; }

// The shared copy, to write next to the user's: only from the user's processes, and only once installed.
static HKEY mirror() {
    if (GetEnvironmentVariableW(L"PS3EYE_NO_COPY", nullptr, 0)) return nullptr;  // test setting (testsettings.h)
    HKEY k;
    return !shared() && RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | kView, &k) == ERROR_SUCCESS
               ? k : nullptr;
}

#define F(n, lo, hi) {L## #n, &Settings::n, lo, hi}
const Field kFields[] = {
    F(autoExposure, 0, 1), {L"exposureLines", &Settings::exposure, 0, 508}, {L"gainStep", &Settings::gain, 0, 79}, F(lift, 100, 775), F(keepBright, 0, 1), F(hdr, 0, 1), F(quick, 0, 1), F(antiFlicker, 0, 3), F(flickerSoft, 0, 1), F(flickerTube, 0, 1), F(lowLatency, 0, 1), F(compress, 0, 1), F(whiteBalance, 0, 2), F(kelvin, 2000, 10000),
    F(red, 0, 255), F(green, 0, 255), F(blue, 0, 444), F(wbSpeed, 1, 100),
    F(adjust, 0, 1), F(brightness, -100, 100), F(tone, 0, 200), F(autoLevels, 0, 1), F(blackPoint, 0, 120), F(whitePoint, 135, 255), F(contrast, 0, 200), F(pivot, 20, 80), F(shadows, -100, 100), F(highlights, -100, 100),
    F(warmth, -50, 50), F(tint, -50, 50), F(gamma, 50, 200), F(saturation, 0, 300), F(vibrance, -100, 100), F(demosaic, 0, 1), F(sharpen, 0, 3), F(sharpness, 10, 300), F(sharpLimit, 5, 200), F(hue, -180, 180),
    F(mirror, 0, 1), F(flip, 0, 1), F(denoise, 0, 1), F(denoiseStrength, 1, 100), F(denoiseAuto, 0, 1),
    F(shading, 0, 1), F(shadingStrength, 0, 100), F(darkFrame, 0, 1),
    F(micClean, 0, 1), F(micNoise, 0, 3), F(micStrength, 0, 100), F(micVoice, 0, 1), F(micCutoff, 50, 300)};
#undef F
const int kNumFields = sizeof kFields / sizeof kFields[0];

// MonitorMage's contrast around a pivot matches equal and opposite shadows and
// highlights within 0.003 of full scale at a pivot of 50, so there is no third curve.
void linkTone(Settings &s, int Settings::*changed) {
    if (changed == &Settings::contrast || changed == &Settings::pivot) {
        const double c = s.contrast - 100, q = s.pivot / (100.0 - s.pivot), r = q * q;  // r: highlights / -shadows
        s.shadows = (std::min)((std::max)((int)lround(-2 * c / (1 + r)), -100), 100);
        s.highlights = (std::min)((std::max)((int)lround(2 * c * r / (1 + r)), -100), 100);
    } else if (changed == &Settings::shadows || changed == &Settings::highlights) {
        s.contrast = 100 + (int)lround((s.highlights - s.shadows) / 2.0);
        if (s.shadows * s.highlights < 0)
            s.pivot = (std::min)((std::max)((int)lround(100 - 100 / (1 + sqrt(-(double)s.highlights / s.shadows))), 20), 80);
    }
}

// A value of this camera's own. Users may not make keys in the shared copy, so the camera is part of the name.
static std::wstring ownName(const wchar_t *name, const std::wstring &camera) { return camera.empty() ? name : name + (L" " + camera); }

Settings loadSettings(const std::wstring &camera) {
    Settings s;
    HKEY k;
    if (RegOpenKeyExW(root(), kKey, 0, KEY_QUERY_VALUE | kView, &k) != ERROR_SUCCESS) return s;
    bool toned = false;
    for (const Field &f : kFields) {
        DWORD v, cb = sizeof v, type;
        // Saved until 23 December: exposure in steps of two lines, and a gain scale without 2x to 3.9x.
        const wchar_t *old = f.p == &Settings::exposure ? L"exposure" : f.p == &Settings::gain ? L"gain" : nullptr;
        auto has = [&](const std::wstring &name) { return RegQueryValueExW(k, name.c_str(), nullptr, &type, (BYTE *)&v, &(cb = sizeof v)) == ERROR_SUCCESS && type == REG_DWORD; };
        if (has(ownName(f.name, camera)) || has(f.name))
            s.*f.p = (int)v < f.min ? f.min : (int)v > f.max ? f.max : (int)v, toned |= f.p == &Settings::shadows;  // values are untrusted
        else if (old && has(old) && v < 255)
            s.*f.p = f.p == &Settings::exposure ? 2 * (int)v : v < 16 ? (int)v : v < 64 ? (int)v + 16 : 79;
    }
    RegCloseKey(k);
    if (!toned) linkTone(s, &Settings::contrast);  // saved before shadows and highlights: contrast had a curve of its own, as steep in the middle
    s.kelvin = (s.kelvin + 50) / 100 * 100;  // saved before the slider moved in 100 K steps
    return s;
}

static void putFields(HKEY k, const Settings &s, const std::wstring &camera) {
    for (const Field &f : kFields) {  // only changed values, so watchers see as few changes as possible
        DWORD v = (DWORD)(s.*f.p), old, cb = sizeof old, type;
        const std::wstring name = ownName(f.name, camera);
        if (RegQueryValueExW(k, name.c_str(), nullptr, &type, (BYTE *)&old, &cb) || type != REG_DWORD || old != v)
            RegSetValueExW(k, name.c_str(), 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    }
    RegCloseKey(k);
}

void saveSettings(const Settings &s, const std::wstring &camera) {
    HKEY k;
    if (!RegCreateKeyExW(root(), kKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | kView, nullptr, &k, nullptr))
        putFields(k, s, camera);
    if (HKEY m = mirror()) putFields(m, s, camera);
}

void shareSettings() {
    HKEY k, m = mirror();
    if (m && !RegOpenKeyExW(root(), kKey, 0, KEY_QUERY_VALUE | kView, &k)) {
        std::vector<BYTE> data(65536);
        wchar_t name[256];
        for (DWORD i = 0;; i++) {
            DWORD len = _countof(name), type, cb = (DWORD)data.size();
            const LONG r = RegEnumValueW(k, i, name, &len, nullptr, &type, data.data(), &cb);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (!r && wcsncmp(name, L"calibrate", 9)) RegSetValueExW(m, name, 0, type, data.data(), cb);
        }
        RegCloseKey(k);
    }
    if (m) RegCloseKey(m);
}

static bool query(const wchar_t *name, DWORD type, void *data, DWORD size) {
    DWORD cb = size, t;
    return RegGetValueW(root(), kKey, name, RRF_RT_ANY | RRF_SUBKEY_WOW6464KEY, &t, data, &cb) == ERROR_SUCCESS && t == type &&
           cb == size;
}

static void store(const wchar_t *name, DWORD type, const void *data, DWORD size, bool mirrored = true) {
    auto put = [&](HKEY k) {  // only what changed: each write ends up on the disk, and wakes all that watch the settings
        std::vector<BYTE> is(size);
        DWORD was, cb = size;
        if (RegQueryValueExW(k, name, nullptr, &was, is.data(), &cb) || was != type || cb != size || memcmp(is.data(), data, size))
            RegSetValueExW(k, name, 0, type, (const BYTE *)data, size);
        RegCloseKey(k);
    };
    HKEY k;
    if (!RegCreateKeyExW(root(), kKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | kView, nullptr, &k, nullptr)) put(k);
    if (HKEY m = mirrored ? mirror() : nullptr) put(m);
}

static bool savedShading(uint16_t map[kShadeN], const std::wstring &camera) {
    if (!query(ownName(L"shadingMap", camera).c_str(), REG_BINARY, map, kShadeN * 2) && !query(L"shadingMap", REG_BINARY, map, kShadeN * 2)) return false;
    for (int i = 0; i < kShadeN; i++)  // untrusted: gains 0.25 .. 8
        if (map[i] < 1024 || map[i] > 32768) return false;
    return true;
}

bool loadShading(uint16_t map[kShadeN], const std::wstring &camera) {
    static_assert(sizeof kDefaultShading == kShadeN * 2, "built-in shading table size");
    if (!savedShading(map, camera)) memcpy(map, kDefaultShading, sizeof kDefaultShading);
    return true;
}

bool ownShading(const std::wstring &camera) {
    uint16_t map[kShadeN];
    return savedShading(map, camera);
}

void saveShading(const uint16_t map[kShadeN], const std::wstring &camera) { store(ownName(L"shadingMap", camera).c_str(), REG_BINARY, map, kShadeN * 2); }

static std::wstring darkFolder(bool sharedCopy = shared()) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(sharedCopy ? L"ProgramData" : L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    return std::wstring(base) + L"\\PS3 Eye Camera\\dark";
}

struct DarkHeader { uint32_t magic, w, h, fps, lines; int16_t black[2][4]; };
static const uint32_t kDarkMagic = 0x4B445350, kDarkPacked = 0x50445350;  // "PSDK": plain 16-bit numbers, until 1.2.76; "PSDP": packed
// A map is mostly chance: its values are off by half a code, so a quarter of a code at the highest gain (and less at any other) is fine enough.
// What is left no code gets smaller than Windows' own does: on 46 real files PNG, LZMS and the entropy came within 4 % of each other.
static const int kDarkStep = 16;

static std::vector<uint8_t> packed(const void *data, size_t n) {  // empty: failed
    COMPRESSOR_HANDLE c;
    std::vector<uint8_t> out(n + n / 8 + 4096);
    SIZE_T got = 0;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &c)) return {};
    out.resize(Compress(c, data, n, out.data(), out.size(), &got) ? got : 0);
    CloseCompressor(c);
    return out;
}

static bool unpacked(const uint8_t *data, size_t size, void *out, size_t n) {  // false: not exactly n bytes
    DECOMPRESSOR_HANDLE d;
    SIZE_T got = 0;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &d)) return false;
    const bool ok = Decompress(d, data, size, out, n, &got) && got == n;
    CloseDecompressor(d);
    return ok;
}

// All of a file, which is closed again at once: whoever saves it meanwhile can't put the new one in place while it is open. Empty: none, or too large.
static std::vector<uint8_t> wholeFile(const std::wstring &path) {
    std::vector<uint8_t> v;
    if (path.empty() || path[0] == L'\\') return v;  // no folder
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return v;
    LARGE_INTEGER size;
    DWORD got = 0;
    if (GetFileSizeEx(f, &size) && size.QuadPart < 4 << 20) v.resize((size_t)size.QuadPart);
    if (!ReadFile(f, v.data(), (DWORD)v.size(), &got, nullptr)) got = 0;
    CloseHandle(f);
    v.resize(got);
    return v;
}

// 5: as 4 (gamma undone, black level raised, fixed and sliding pattern apart), with 4 KB packets. Older maps (dark-* to dark4-*) don't fit and are ignored.
static const wchar_t kDarkName[] = L"\\dark5-", kBiasName[] = L"\\bias5-";

// The fast modes got another reference current on 26 December (kFastCurrent), and with it another pattern: "b".
int darkRate(int w, int fps) { return w == 640 && fps == 40 ? 50 : w == 640 && fps == 150 ? 135 : w == 320 && fps == 93 ? 90 : fps; }  // 93 was called 90 until 30 December; 150 (Camera::kNarrow) has 135's clock
static std::wstring darkName(const std::wstring &camera, int w, int fps, bool bias) {
    fps = darkRate(w, fps);
    return (bias ? kBiasName : kDarkName) + camera + L"-" + std::to_wstring(w) + L"-" + std::to_wstring(fps) + (fps >= (w == 640 ? 90 : 225) ? L"b.bin" : L".bin");
}
static std::wstring darkFile(const std::wstring &camera, int w, int fps, bool bias) {
    std::wstring d = darkFolder();
    return d.empty() ? d : d + darkName(camera, w, fps, bias);
}

static bool loadMap(const std::wstring &camera, int w, int fps, bool bias, DarkMaps &m) {
    const std::vector<uint8_t> file = wholeFile(darkFile(camera, w, fps, bias));
    DarkHeader hd = {};
    if (file.size() < sizeof hd) return false;
    memcpy(&hd, file.data(), sizeof hd);
    const int h = w * 3 / 4, n = w * h;
    if ((hd.magic != kDarkMagic && hd.magic != kDarkPacked) || (int)hd.w != w || (int)hd.h != h || darkRate(w, hd.fps) != darkRate(w, fps) ||
        (hd.lines && (hd.lines < (uint32_t)h || hd.lines > 1024))) return false;  // untrusted: everything checked
    const size_t all = n + hd.lines * w, size = file.size() - sizeof hd;
    const uint8_t *data = file.data() + sizeof hd;
    m.fixed.resize(n), m.sliding.resize(all - n);
    if (hd.magic == kDarkPacked) {
        std::vector<uint8_t> z(all * 2);  // as saveDark makes them
        if (!unpacked(data, size, z.data(), z.size())) return false;
        auto value = [&](size_t i) { const int v = z[i] | z[all + i] << 8; return (int16_t)(((v >> 1) ^ -(v & 1)) * kDarkStep); };
        for (size_t i = 0; i < (size_t)n; i++) m.fixed[i] = value(i);
        for (size_t i = n; i < all; i++) m.sliding[i - n] = value(i);
    } else {
        if (size < all * 2) return false;
        memcpy(m.fixed.data(), data, n * 2);
        if (all > (size_t)n) memcpy(m.sliding.data(), data + n * 2, (all - n) * 2);
    }
    m.camera = camera, m.w = w, m.h = h, m.fps = fps, m.lines = hd.lines, m.bias = bias;
    memcpy(m.black, hd.black, sizeof m.black);
    return true;
}

// Dark frames captured before 28 December can have a wrong black level at 375 fps (9 or 14 instead of 18), which made the picture blue.
// Their pattern is right, and at 300 fps black is the same within a code (measured 30 December).
static bool fits(const DarkMaps &d) { return std::all_of(d.black[0], d.black[0] + 4, darkFits); }
bool loadDark(const std::wstring &camera, int w, int fps, DarkMaps &m) {
    if (loadMap(camera, w, fps, false, m)) {
        if (fits(m)) return true;
        if (DarkMaps o; w == 320 && fps == 375 && loadMap(camera, 320, 300, false, o) && fits(o)) { memcpy(m.black, o.black, sizeof m.black); return true; }
    }
    return loadMap(camera, w, fps, true, m);
}

// Writes a file in the dark folder, and once installed also its shared copy (best effort).
static bool putDark(const std::wstring &name, const std::vector<std::pair<const void *, size_t>> &parts) {
    const std::wstring own = L"." + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId()) + L".tmp";  // others may be writing the same
    const std::wstring dir = darkFolder(), path = dir + name, tmp = path + own;  // written whole, then put in place, so a reader never sees half a file
    auto place = [](const std::wstring &from, const std::wstring &to) {  // somebody may be reading the old one
        for (int i = 0; i < 20; i++, Sleep(10)) if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        return false;
    };
    if (dir.empty()) return false;
    CreateDirectoryW(dir.substr(0, dir.rfind(L'\\')).c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    DWORD put = 0;
    for (auto &p : parts) ok = ok && (!p.second || (WriteFile(f, p.first, (DWORD)p.second, &put, nullptr) && put == p.second));
    CloseHandle(f);
    ok = ok && place(tmp, path);
    if (!ok) DeleteFileW(tmp.c_str());
    const std::wstring all = darkFolder(true), copy = all + name, ctmp = copy + own;
    if (ok && !shared() && !all.empty() && GetFileAttributesW(all.c_str()) != INVALID_FILE_ATTRIBUTES &&
        !(CopyFileW(path.c_str(), ctmp.c_str(), FALSE) && place(ctmp, copy)))
        DeleteFileW(ctmp.c_str());
    return ok;
}

static void dropDark(const std::wstring &name) {  // and its shared copy
    for (bool all : {false, true}) if (const std::wstring dir = darkFolder(all); !dir.empty()) DeleteFileW((dir + name).c_str());
}

bool saveDark(const DarkMaps &m) {
    if ((int)m.fixed.size() != m.w * m.h || (int)m.sliding.size() != m.lines * m.w) return false;
    DarkHeader hd = {kDarkPacked, (uint32_t)m.w, (uint32_t)m.h, (uint32_t)m.fps, (uint32_t)m.lines};
    memcpy(hd.black, m.black, sizeof hd.black);
    const size_t n = m.fixed.size(), all = n + m.sliding.size();
    std::vector<uint8_t> z(all * 2);  // 0, -1, 1, -2 .. as 0, 1, 2, 3 ..: first all low bytes, then the high ones, nearly all 0
    for (size_t i = 0; i < all; i++) {
        const int q = (int)floor((i < n ? m.fixed[i] : m.sliding[i - n]) / (double)kDarkStep + 0.5), v = q < 0 ? -2 * q - 1 : 2 * q;
        z[i] = (uint8_t)v, z[all + i] = (uint8_t)(v >> 8);
    }
    const auto p = packed(z.data(), z.size());
    if (p.empty() || !putDark(darkName(m.camera, m.w, m.fps, m.bias), {{&hd, sizeof hd}, {p.data(), p.size()}})) return false;
    if (!m.bias && fits(m)) dropDark(darkName(m.camera, m.w, m.fps, true));  // it was for the time until now
    return true;
}

// Once after an update: files of before 1.2.77 get packed, and the ones that nothing reads go.
void tidyDark() {
    const std::wstring dir = darkFolder();
    WIN32_FIND_DATAW fd;
    HANDLE h = dir.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW((dir + L"\\*5-*-*-*.bin").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> names;
    do names.push_back(fd.cFileName);
    while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const std::wstring &name : names) {
        const bool bias = !name.compare(0, 6, kBiasName + 1);
        if (!bias && name.compare(0, 6, kDarkName + 1)) continue;
        const size_t f = name.rfind(L'-'), w = name.rfind(L'-', f - 1);
        if (w < 6) continue;
        const std::wstring camera = name.substr(6, w - 6);
        const int width = _wtoi(&name[w + 1]), fps = _wtoi(&name[f + 1]);
        if ((width != 640 && width != 320) || fps <= 0) continue;
        if (darkName(camera, width, fps, bias) != L"\\" + name) { dropDark(L"\\" + name); continue; }  // another name now, see darkRate and darkName
        if (DarkMaps d; bias && loadMap(camera, width, fps, false, d) && fits(d)) { dropDark(L"\\" + name); continue; }
        const std::vector<uint8_t> file = wholeFile(dir + L"\\" + name);
        if (DarkMaps m; file.size() > 4 && !memcmp(file.data(), &kDarkMagic, 4) && loadMap(camera, width, fps, bias, m)) saveDark(m);
    }
}

bool hasDark(const std::wstring &camera, int w, int fps) {
    return GetFileAttributesW(darkFile(camera, w, fps, false).c_str()) != INVALID_FILE_ATTRIBUTES ||
           GetFileAttributesW(darkFile(camera, w, fps, true).c_str()) != INVALID_FILE_ATTRIBUTES;
}

DarkState darkState(const std::wstring &camera, int w, int fps) {
    DarkMaps m;
    const bool any = loadDark(camera, w, fps, m);
    return any && !m.bias ? kDarkSaved : GetFileAttributesW(darkFile(camera, w, fps, false).c_str()) != INVALID_FILE_ATTRIBUTES ? kDarkDamaged : any ? kDarkBias : kDarkMissing;
}

static const uint32_t kPixelMagic = 0x58505350, kPixelPacked = 0x50505350;  // "PSPX": plain, until 1.2.76; "PSPP"
static const size_t kPixelBytes = (size_t)kPixelLevels * 640 * 480;
static std::wstring pixelName(const std::wstring &camera) { return L"\\pixels1-" + camera + L".bin"; }

bool loadPixels(const std::wstring &camera, std::vector<int8_t> &map) {
    const std::vector<uint8_t> file = wholeFile(darkFolder() + pixelName(camera));
    uint32_t magic = 0;
    if (file.size() < sizeof magic) return false;
    memcpy(&magic, file.data(), sizeof magic);
    const uint8_t *data = file.data() + sizeof magic;
    map.resize(kPixelBytes);
    if (magic == kPixelPacked) return unpacked(data, file.size() - sizeof magic, map.data(), kPixelBytes);
    if (magic != kPixelMagic || file.size() != sizeof magic + kPixelBytes) return false;
    memcpy(map.data(), data, kPixelBytes);
    return true;
}

bool savePixels(const std::wstring &camera, const std::vector<int8_t> &map) {
    if (map.size() != kPixelBytes) return false;
    const auto p = packed(map.data(), map.size());
    return !p.empty() && putDark(pixelName(camera), {{&kPixelPacked, sizeof kPixelPacked}, {p.data(), p.size()}});
}

bool hasPixels(const std::wstring &camera) {
    const std::wstring dir = darkFolder();
    return !dir.empty() && GetFileAttributesW((dir + pixelName(camera)).c_str()) != INVALID_FILE_ATTRIBUTES;
}

int darkCount(const std::wstring &camera, bool bias) {
    std::wstring dir = darkFolder();
    if (dir.empty()) return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + (bias ? kBiasName : kDarkName) + camera + L"-*.bin").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n += !wcsstr(fd.cFileName, L"-640-90.bin") && !wcsstr(fd.cFileName, L"-640-40.bin") && !wcsstr(fd.cFileName, L"-320-225.bin");  // not used any more, see darkName
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

std::wstring chosenCamera() {
    wchar_t id[64] = L"";
    DWORD cb = sizeof id;
    return RegGetValueW(root(), kKey, L"camera", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, id, &cb) ? L"" : id;
}

void chooseCamera(const std::wstring &camera) { store(L"camera", REG_SZ, camera.c_str(), (DWORD)(camera.size() + 1) * sizeof(wchar_t)); }

// Changes when another camera can have come to a port: when Windows last found one there, the PC's starts, and how long it has slept in all.
struct Plugged { unsigned long long arrival; unsigned long boot; long long slept; };
static Plugged pluggedIn(const std::wstring &port) {
    static const DEVPROPKEY kArrival = {{0x83da6326, 0x97a6, 0x4088, {0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29}}, 102};  // DEVPKEY_Device_LastArrivalDate
    Plugged p = {};
    DEVINST dev;
    DEVPROPTYPE type;
    FILETIME t = {};
    ULONG size = sizeof t;
    std::wstring name = L"USB\\VID_1415&PID_2000&MI_00\\" + port;
    if (!CM_Locate_DevNodeW(&dev, &name[0], CM_LOCATE_DEVNODE_NORMAL) && !CM_Get_DevNode_PropertyW(dev, &kArrival, &type, (BYTE *)&t, &size, 0))
        p.arrival = (unsigned long long)t.dwHighDateTime << 32 | t.dwLowDateTime;
    DWORD cb = sizeof p.boot;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management\\PrefetchParameters", L"BootId", RRF_RT_REG_DWORD, nullptr, &p.boot, &cb);
    ULONGLONG awake;
    QueryUnbiasedInterruptTime(&awake);
    p.slept = (long long)(GetTickCount64() / 1000) - (long long)(awake / 10000000);
    return p;
}

// What was found, here too: Windows' camera service may not write to the registry.
static std::mutex foundLock;
static std::map<std::wstring, std::wstring> found;

std::wstring cameraOn(const std::wstring &port, bool *sure) {
    wchar_t v[200] = L"";
    DWORD cb = sizeof v;
    std::wstring saved[2], camera = port;
    if (!RegGetValueW(root(), kKey, (L"port " + port).c_str(), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, v, &cb)) saved[1] = v;
    {
        std::lock_guard<std::mutex> lk(foundLock);
        if (const auto f = found.find(port); f != found.end()) saved[0] = f->second;
    }
    const Plugged now = pluggedIn(port);
    if (sure) *sure = false;
    for (const std::wstring &s : saved) {  // the registry's last, so it decides if neither is sure
        wchar_t name[64] = L"";
        Plugged was = {};
        if (swscanf_s(s.c_str(), L"%63s %llx %lx %lld", name, (unsigned)_countof(name), &was.arrival, &was.boot, &was.slept) != 4) continue;
        bool good = true;  // untrusted, and part of file names
        for (const wchar_t *c = name; *c; c++) good &= *c < 128 && (iswalnum(*c) || *c == L'&' || *c == L'_');
        if (!good) continue;
        camera = name;
        if (now.arrival && now.arrival == was.arrival && now.boot == was.boot && llabs(now.slept - was.slept) <= 5) {
            if (sure) *sure = true;
            break;
        }
    }
    return camera;
}

void rememberCamera(const std::wstring &port, const std::wstring &camera) {
    const Plugged p = pluggedIn(port);
    wchar_t v[200];
    swprintf_s(v, L"%.63s %llx %lx %lld", camera.c_str(), p.arrival, p.boot, p.slept);
    store((L"port " + port).c_str(), REG_SZ, v, (DWORD)(wcslen(v) + 1) * sizeof *v);
    std::lock_guard<std::mutex> lk(foundLock);
    found[port] = v;
}

// First when, as the registry's may be older than what Windows' camera service could keep only here.
static std::wstring keptText(const std::wstring &camera) {
    wchar_t v[200] = L"";
    DWORD cb = sizeof v;
    std::wstring s = RegGetValueW(root(), kKey, (L"last " + camera).c_str(), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, v, &cb) ? L"" : v;
    std::lock_guard<std::mutex> lk(foundLock);
    if (const auto f = found.find(L"last " + camera); f != found.end() && _wcstoui64(f->second.c_str(), nullptr, 10) > _wcstoui64(s.c_str(), nullptr, 10)) s = f->second;
    return s;
}

Kept keptFor(const std::wstring &camera) {
    Kept k;
    unsigned long long when;
    const auto in = [](double v, double lo, double hi) { return v >= lo && v <= hi; };  // untrusted; false for what isn't a number
    if (swscanf_s(keptText(camera).c_str(), L"%llu %lf %lf %lf %d %lf %lf %lf %lf %lf %lf %lf", &when, &k.light, &k.extra, &k.most, &k.less, &k.red, &k.green, &k.blue, &k.black, &k.white, &k.room, &k.top) < 11 ||  // before 1.1.47 without the last
        !in(k.light, 0, 100) || !in(k.extra, 1, 4) || !in(k.most, 0, 100) || !in(k.less, 0, 8) || !in(k.red, 0, 1024) || !in(k.green, 0, 1024) || !in(k.blue, 0, 1024) ||
        !in(k.black, 0, 120) || !in(k.white, 135, 255) || !in(k.room, -1, 1) || !in(k.top, 1, 8)) return Kept();
    return k;
}

void keep(const std::wstring &camera, const Kept &k) {
    if (camera.empty()) return;
    wchar_t v[200];
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    swprintf_s(v, L"%llu %.4g %.3g %.4g %d %.4g %.4g %.4g %.3g %.4g %.3g %.3g", (unsigned long long)t.dwHighDateTime << 32 | t.dwLowDateTime, k.light, k.extra, k.most, k.less, k.red, k.green, k.blue, k.black, k.white, k.room, k.top);
    if (const std::wstring was = keptText(camera); was.size() > 20 && was.find(L' ') != was.npos && !wcscmp(was.c_str() + was.find(L' '), wcschr(v, L' '))) return;  // each write wakes all that watch the settings
    store((L"last " + camera).c_str(), REG_SZ, v, (DWORD)(wcslen(v) + 1) * sizeof *v);
    std::lock_guard<std::mutex> lk(foundLock);
    found[L"last " + camera] = v;
}

void tellVideo(const std::wstring &camera, double period) {
    if (camera.empty() || fabs(videoOf(camera) - period) < 1e-6) return;
    const DWORD v = (DWORD)llround((std::min)(period, 4000.0) * 1e6);
    store((L"video " + camera).c_str(), REG_DWORD, &v, sizeof v);
}
double videoOf(const std::wstring &camera) {
    DWORD v;
    return query((L"video " + camera).c_str(), REG_DWORD, &v, sizeof v) ? v / 1e6 : 0;
}

std::vector<float> specks(std::vector<float> v) {
    const int w = 640, h = 480;
    // Rows and columns have patterns that all cameras share, and that change with the packets: off, for each colour.
    for (int c = 0; c < 4; c++) {
        for (int y = c >> 1; y < h; y += 2) {
            float s = 0;
            for (int x = c & 1; x < w; x += 2) s += v[y * w + x];
            for (int x = c & 1; x < w; x += 2) v[y * w + x] -= s / (w / 2);
        }
        for (int x = c & 1; x < w; x += 2) {
            float s = 0;
            for (int y = c >> 1; y < h; y += 2) s += v[y * w + x];
            for (int y = c >> 1; y < h; y += 2) v[y * w + x] -= s / (h / 2);
        }
    }
    std::vector<float> out(v.size()), size(v.size());
    for (int y = 2; y < h - 2; y++) for (int x = 2; x < w - 2; x++) {  // the scene is mostly smooth: off with the four neighbours of the same colour
        const float *p = &v[y * w + x];
        size[y * w + x] = fabsf(out[y * w + x] = *p - (p[-2] + p[2] + p[-2 * w] + p[2 * w]) / 4);
    }
    std::nth_element(size.begin(), size.begin() + size.size() / 2, size.end());
    const float most = 4 * size[size.size() / 2];
    for (float &x : out) x = (std::max)(-most, (std::min)(most, x));  // a lamp, or a pixel that is always bright, must not decide
    return out;
}

// The cameras with dark or bias frames of the mode that tells them apart.
static std::vector<std::wstring> knownCameras() {
    std::vector<std::wstring> all;
    const std::wstring dir = darkFolder(), end = L"-640-60.bin";
    for (const std::wstring start : {kDarkName, kBiasName}) {
        WIN32_FIND_DATAW fd;
        HANDLE h = dir.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW((dir + start + L"*" + end).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring f = fd.cFileName;
            const size_t from = start.size() - 1;
            if (f.size() <= from + end.size()) continue;
            const std::wstring name = f.substr(from, f.size() - from - end.size());
            if (std::find(all.begin(), all.end(), name) == all.end()) all.push_back(name);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return all;
}

bool anySpecks() { return !knownCameras().empty(); }

std::wstring newCameraName() {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    wchar_t made[40];
    swprintf_s(made, L"eye_%08lx%08lx", t.dwHighDateTime, t.dwLowDateTime);
    return made;
}

std::wstring whoseSpecks(const std::vector<float> &own, const std::wstring &last, double *match) {
    // From one frame a camera's own specks match by 0.17, another's by 0.005 at most; from four by 0.32 (measured 25 December).
    const double kSame = 0.06;
    std::wstring who;
    double best = kSame;
    bool lastKnown = false;
    if (match) *match = 0;
    for (const std::wstring &name : knownCameras()) {
        DarkMaps m;
        if (!loadDark(name, 640, 60, m)) continue;
        const std::vector<float> its = specks(std::vector<float>(m.fixed.begin(), m.fixed.end()));
        double ab = 0, aa = 1e-9, bb = 1e-9;
        for (size_t i = 0; i < own.size(); i++) ab += own[i] * its[i], aa += own[i] * own[i], bb += its[i] * its[i];
        const double r = ab / sqrt(aa * bb);
        if (match) *match = (std::max)(*match, r);
        lastKnown |= name == last;
        if (r > kSame && name == last) return last;  // one camera can have frames under two names, from the time they went by port
        if (r > best) best = r, who = name;
    }
    if (!who.empty()) return who;
    return lastKnown ? newCameraName() : last;
}

std::vector<int16_t> maskedPattern(std::vector<float> v) {
    const int w = 640, h = (int)v.size() / w;
    std::vector<float> size(v.size());
    for (int y = 0; y < h; y++) {
        const float m = std::accumulate(&v[y * w], &v[y * w] + w, 0.f) / w;
        for (int x = 0; x < w; x++) v[y * w + x] -= m;
    }
    for (int c = 0; c < 2; c++) for (int x = 0; x < w; x++) {  // columns have a part that all cameras share
        float s = 0;
        for (int y = c; y < h; y += 2) s += v[y * w + x] / ((h + 1 - c) / 2);
        for (int y = c; y < h; y += 2) v[y * w + x] -= s;
    }
    for (size_t i = 0; i < v.size(); i++) size[i] = fabsf(v[i]);
    std::nth_element(size.begin(), size.begin() + size.size() / 2, size.end());
    const float most = (std::min)(16000.f, 4 * size[size.size() / 2]);
    std::vector<int16_t> out(v.size());
    for (size_t i = 0; i < v.size(); i++) out[i] = (int16_t)lround((std::max)(-most, (std::min)(most, v[i])));
    return out;
}

static const wchar_t kMaskedName[] = L"\\masked1-";
static std::vector<int16_t> maskedOf(const std::wstring &camera) {
    const std::vector<uint8_t> file = wholeFile(darkFolder() + kMaskedName + camera + L".bin");
    std::vector<int16_t> v(640 * 7);
    if (file.size() != v.size() * 2) return {};
    memcpy(v.data(), file.data(), file.size());
    return v;
}
bool hasMasked(const std::wstring &camera) { return !maskedOf(camera).empty(); }
bool saveMasked(const std::wstring &camera, const std::vector<int16_t> &own) { return putDark(kMaskedName + camera + L".bin", {{own.data(), own.size() * 2}}); }

std::wstring whoseMasked(const std::vector<int16_t> &own, const std::wstring &last, double *match) {
    std::wstring who;
    double best = 0.12;  // from 16 frames a camera's own rows match by 0.5 or more, another's by 0.03 at most (measured 25 December)
    if (match) *match = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = darkFolder().empty() ? INVALID_HANDLE_VALUE : FindFirstFileW((darkFolder() + kMaskedName + L"*.bin").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return who;
    do {
        const std::wstring f = fd.cFileName, name = f.substr(wcslen(kMaskedName) - 1, f.size() - wcslen(kMaskedName) - 3);
        const std::vector<int16_t> its = maskedOf(name);
        if (its.size() != own.size()) continue;
        double ab = 0, aa = 1e-9, bb = 1e-9;
        for (size_t i = 0; i < own.size(); i++) ab += (double)own[i] * its[i], aa += (double)own[i] * own[i], bb += (double)its[i] * its[i];
        const double r = ab / sqrt(aa * bb);
        if (match) *match = (std::max)(*match, r);
        if (r > best || (r > 0.12 && name == last)) who = name, best = name == last ? 1 : r;  // last wins: one camera can have two names
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return who;
}

static std::map<DWORD, std::wstring> numbered() {  // which camera has which number
    std::map<DWORD, std::wstring> used;
    DWORD v;
    HKEY k;
    if (!RegOpenKeyExW(root(), kKey, 0, KEY_QUERY_VALUE | kView, &k)) {
        wchar_t name[128];
        for (DWORD i = 0;; i++) {
            DWORD len = _countof(name), type, cb = sizeof v;
            const LONG r = RegEnumValueW(k, i, name, &len, nullptr, &type, (BYTE *)&v, &cb);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (!r && type == REG_DWORD && !wcsncmp(name, L"number ", 7)) used.insert({v, name + 7});
        }
        RegCloseKey(k);
    }
    return used;
}

std::wstring cameraNumbered(int number) {
    const auto used = numbered();
    const auto u = used.find((DWORD)number);
    return u == used.end() ? L"" : u->second;
}

int cameraNumber(const std::wstring &camera) {
    DWORD v = 0;
    auto known = [&] { return query((L"number " + camera).c_str(), REG_DWORD, &v, sizeof v) && v > 0 && v < 1000; };
    if (known()) return (int)v;
    struct One {  // two programs may see two new cameras at the same moment
        HANDLE h = CreateMutexW(nullptr, FALSE, L"Local\\PS3 Eye Camera numbers");
        const bool mine = h && WaitForSingleObject(h, 2000) != WAIT_TIMEOUT;
        ~One() { if (mine) ReleaseMutex(h); if (h) CloseHandle(h); }
    } one;
    if (known()) return (int)v;
    const auto used = numbered();
    for (v = 1; used.count(v);) v++;
    store((L"number " + camera).c_str(), REG_DWORD, &v, sizeof v);
    return (int)v;
}

std::wstring givenName(const std::wstring &camera) {
    wchar_t v[64] = L"";
    DWORD cb = sizeof v;
    if (camera.empty() || RegGetValueW(root(), kKey, (L"name " + camera).c_str(), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, v, &cb)) return L"";
    for (const wchar_t *c = v; *c; c++) if (*c < 32) return L"";  // untrusted
    return v;
}
void giveName(const std::wstring &camera, const std::wstring &name) {
    store((L"name " + camera).c_str(), REG_SZ, name.c_str(), (DWORD)(name.size() + 1) * sizeof(wchar_t));
}

static const wchar_t kInstances[] = L"Software\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\";
std::wstring entryKey(int number) { return number == 1 ? L"PS3 Eye Camera" : L"PS3 Eye Camera " + std::to_wstring(number); }  // the first is from when there was one for all
std::wstring entryClass(int number) {  // 62 to 64 and 6C are taken: settings page, media source, microphone effect, IPS3EyeWhich
    wchar_t t[40];
    swprintf_s(t, L"{%08X-7F3B-4E0B-9B52-3D0C2E5A9E01}", number > 2 ? 0x6E2A4C80 + number - 3 : number > 1 ? 0x6E2A4C65 : 0x6E2A4C61);
    return t;
}
bool isListed(int number) {
    return number >= 1 && number <= kListed && (number <= kAlways || !RegGetValueW(HKEY_CURRENT_USER, (kInstances + entryKey(number)).c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, nullptr, nullptr));
}

int entryFor(const std::vector<int> &numbers, int entry) {
    auto has = [&](int n) { return std::find(numbers.begin(), numbers.end(), n) - numbers.begin(); };
    if (has(entry) < (ptrdiff_t)numbers.size()) return (int)has(entry);
    // Not attached. Another numbered entry's camera never takes its place, so nobody gets the wrong room; one without an entry of its own does.
    int free = 0;
    for (int e = 1; e < entry; e++) free += has(e) == (ptrdiff_t)numbers.size();
    std::vector<int> more;
    for (int n : numbers) if (n > kListed) more.push_back(n);
    std::sort(more.begin(), more.end());
    return free < (int)more.size() ? (int)has(more[free]) : -1;
}

int calibration(const std::wstring &camera) {
    DWORD v = kCalIdle;
    return query(ownName(L"calibrate", camera).c_str(), REG_DWORD, &v, sizeof v) ? (int)v : kCalIdle;
}

void setCalibration(int state, const std::wstring &camera) {
    DWORD v = (DWORD)state;
    store(ownName(L"calibrate", camera).c_str(), REG_DWORD, &v, sizeof v, false);  // not shared: the media source never calibrates
}

SettingsWatch::SettingsWatch() {
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    RegCreateKeyExW(root(), kKey, 0, nullptr, 0, KEY_NOTIFY | KEY_QUERY_VALUE | kView, nullptr, &key_, nullptr);
    rearm();
}

SettingsWatch::~SettingsWatch() {
    if (key_) RegCloseKey(key_);  // also cancels the notification
    if (event_) CloseHandle(event_);
}

void SettingsWatch::rearm() {
    if (key_ && event_) RegNotifyChangeKeyValue(key_, FALSE, REG_NOTIFY_CHANGE_LAST_SET, event_, TRUE);
}

} // namespace ps3eye
