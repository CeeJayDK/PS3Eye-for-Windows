// Self-test of the camera and picture code without DirectShow:
//   eyetest [width fps seconds out.bmp exposure format denoise demosaic]   or   eyetest bench
//   defaults 640 75 3 - auto i420 0. exposure: "auto" or "LINES,GAIN" (0-508, 0-79 steps: gainOf);
//   format: rgb, yuy2 or i420; denoise: 0 (off) or a strength 1-100; then demosaic 1 (sharp) or 0.
//   eyetest dark [folder]: dark frame survey, lens covered (see darkSurvey).
//   eyetest sweep [folder]: which sensor settings give the cleanest dark picture, lens covered (noiseSweep); no folder: a try-out.
//   eyetest scene [folder]: which exposure, gain and frame rate give the cleanest picture of a still scene (sceneSurvey).
// Prints the frame rate, frame-interval spread, processing time, frame-to-frame change of
// the picture (noise, on a still scene) and page faults while streaming; saves the last frame.
#define _CRT_SECURE_NO_WARNINGS
#include "ps3eye.h"
#include "noisemap.h"
#include "image.h"
#include "tasks.h"
#include "names.h"
#include <tlhelp32.h>
#include <psapi.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <thread>
#include <atomic>
#include <string>
#include <random>
#include <set>
#include <vector>
#include <algorithm>
#include <filesystem>
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
#pragma comment(linker, "/STACK:8388608")  // the self-test keeps many Processors in main
#define CHECK(c) do { if (!(c)) { printf("self-test failed: %s (line %d)\n", #c, __LINE__); exit(1); } } while (0)  // also in release builds

using ps3eye::Format;

// The defaults without LumaSharpen, which has a test of its own: the other tests look at single pixels.
struct Plain : ps3eye::Settings {
    Plain() { sharpen = 0; }
    Plain(const ps3eye::Settings &s) : Settings(s) {}
};

// Which camera is which, by made-up sensors: their frames in a folder of their own, the registry in a key of its own.
static void whoTest() {
    using namespace ps3eye;
    wchar_t dir[MAX_PATH], was[MAX_PATH] = L"", wasAll[MAX_PATH] = L"";
    GetTempPathW(MAX_PATH, dir);
    const std::wstring key = L"Software\\PS3 Eye Camera who test " + std::to_wstring(GetCurrentProcessId());  // the 32- and 64-bit tests run side by side
    wcscat_s(dir, (L"ps3eye-who-test-" + std::to_wstring(GetCurrentProcessId())).c_str());
    GetEnvironmentVariableW(L"LOCALAPPDATA", was, MAX_PATH);
    std::error_code gone;
    std::filesystem::remove_all(dir, gone);  // of an earlier test that was stopped: Windows uses a process's number again
    CreateDirectoryW(dir, nullptr);
    SetEnvironmentVariableW(L"LOCALAPPDATA", dir);
    GetEnvironmentVariableW(L"ProgramData", wasAll, MAX_PATH);
    SetEnvironmentVariableW(L"ProgramData", (std::wstring(dir) + L"\\none").c_str());  // else the made-up cameras get into the installed app's folder
    HKEY own, k;
    CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own, nullptr));
    CHECK(!RegCreateKeyExW(own, L"Software\\PS3 Eye Camera", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &k, nullptr));
    RegOverridePredefKey(HKEY_LOCAL_MACHINE, own), RegOverridePredefKey(HKEY_CURRENT_USER, own);
    uint32_t seed = 1;
    auto noise = [&] { float v = 0; for (int i = 0; i < 4; i++) v += (float)((seed = seed * 1664525 + 1013904223) >> 16) / 65536; return (v - 2) * 1.73f; };  // about a bell curve, deviation 1
    std::vector<float> sensor[3];
    for (auto &v : sensor) for (int i = 0; i < 640 * 480; i++) v.push_back(noise() * 3 * 64);
    // A few frames of it: four times as much noise as pattern, a scene, stripes, and a lamp.
    auto film = [&](int k) {
        std::vector<float> v(640 * 480);
        for (int i = 0; i < 640 * 480; i++) {
            const int x = i % 640, y = i / 640;
            v[i] = sensor[k][i] + noise() * 12 * 64 + 5000 + 40.f * x * y / 480 + (y % 7) * 300 + ((x - 300) * (x - 300) + (y - 200) * (y - 200) < 900 ? 60000 : 0);
        }
        return specks(v);
    };
    auto save = [&](int k, const wchar_t *name, bool bias) {
        DarkMaps m;
        m.camera = name, m.w = 640, m.h = 480, m.fps = 60, m.bias = bias;
        std::fill_n(m.black[0], 4, (int16_t)1168);
        for (float v : sensor[k]) m.fixed.push_back((int16_t)v);
        CHECK(saveDark(m));
    };
    double match;
    CHECK(!anySpecks() && whoseSpecks(film(0), L"port_a", &match) == L"port_a" && match == 0);
    save(0, L"port_a", false), save(1, L"port_b", true);
    CHECK(anySpecks());
    CHECK(whoseSpecks(film(0), L"port_a", &match) == L"port_a" && match > 0.15);
    CHECK(whoseSpecks(film(0), L"port_b") == L"port_a" && whoseSpecks(film(1), L"port_a") == L"port_b");  // plugs swapped
    const std::wstring fresh = whoseSpecks(film(2), L"port_a", &match);  // a new camera on a known one's port
    printf("specks: another camera's match by %.4f, its name is %ls\n", match, fresh.c_str());
    CHECK(match < 0.02 && fresh != L"port_a" && fresh != L"port_b" && fresh.size() < 40);
    CHECK(whoseSpecks(film(2), fresh) == fresh && whoseSpecks(film(2), L"port_c") == L"port_c");  // it keeps its name until its specks are known
    save(2, fresh.c_str(), true), save(0, L"port_d", false);  // and one camera under two names
    CHECK(whoseSpecks(film(2), L"port_b") == fresh && whoseSpecks(film(0), L"port_d") == L"port_d" && whoseSpecks(film(0), L"port_a") == L"port_a");
    {   // a wrong black level at 375 fps: the one of 300 fps is used
        DarkMaps m;
        m.camera = L"port_f", m.w = 320, m.h = 240, m.fixed.assign(320 * 240, 112);
        for (int fps : {300, 375}) {
            m.fps = fps, std::fill_n(m.black[0], 4, (int16_t)(fps == 300 ? 1150 : 560));
            CHECK(saveDark(m));
        }
        CHECK(loadDark(L"port_f", 320, 375, m) && m.fps == 375 && m.black[0][3] == 1150 && m.fixed[9] == 112);
    }
    {   // what comes back is within half a step of what was saved, hot pixels and the sliding part too; dark frames replace bias frames
        DarkMaps m, back;
        m.camera = L"port_h", m.w = 320, m.h = 240, m.fps = 150, m.lines = 278, std::fill_n(m.black[0], 4, (int16_t)1168), m.black[1][2] = -3;
        for (int i = 0; i < 320 * 240; i++) m.fixed.push_back((int16_t)(i < 4 ? (i & 1 ? 16383 : -16383) : noise() * 250));
        for (int i = 0; i < 320 * 278; i++) m.sliding.push_back((int16_t)(noise() * 60));
        m.bias = true;
        CHECK(saveDark(m) && loadDark(m.camera, 320, 150, back) && back.bias && darkCount(m.camera, true) == 1);
        m.bias = false;
        CHECK(saveDark(m) && loadDark(m.camera, 320, 150, back) && !back.bias && !darkCount(m.camera, true) && back.lines == 278 && !memcmp(back.black, m.black, sizeof m.black));
        int off = 0;
        for (size_t i = 0; i < m.fixed.size(); i++) off = (std::max)(off, abs(back.fixed[i] - m.fixed[i]));
        for (size_t i = 0; i < m.sliding.size(); i++) off = (std::max)(off, abs(back.sliding[i] - m.sliding[i]));
        // The same as older versions saved it, and in files that no mode uses any more or that are broken.
        wchar_t base[MAX_PATH];
        GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        const std::wstring dir = std::wstring(base) + L"\\PS3 Eye Camera\\dark\\";
        auto size = [&](const std::wstring &name) { WIN32_FILE_ATTRIBUTE_DATA a; return GetFileAttributesExW((dir + name).c_str(), GetFileExInfoStandard, &a) ? (int)a.nFileSizeLow : -1; };
        auto old = [&](const std::wstring &name, uint32_t fps, size_t cut) {
            const uint32_t hd[5] = {0x4B445350, 320, 240, fps, 278};
            FILE *f = _wfopen((dir + name).c_str(), L"wb");
            fwrite(hd, 4, 5, f), fwrite(m.black, 2, 8, f), fwrite(m.fixed.data(), 2, m.fixed.size(), f), fwrite(m.sliding.data(), 2, m.sliding.size() - cut, f), fclose(f);
        };
        const int less = size(L"dark5-port_h-320-150.bin");
        old(L"dark5-port_h-320-150.bin", 150, 0), old(L"bias5-port_h-320-150.bin", 150, 0), old(L"bias5-port_h-320-100.bin", 100, 0), old(L"dark5-port_h-320-225.bin", 225, 0), old(L"dark5-port_h-320-60.bin", 60, 9);
        const int big = size(L"dark5-port_h-320-150.bin");
        CHECK(loadDark(m.camera, 320, 150, back) && back.fixed == m.fixed && back.sliding == m.sliding);
        tidyDark();
        CHECK(size(L"dark5-port_h-320-150.bin") == less && size(L"bias5-port_h-320-150.bin") < 0 && size(L"bias5-port_h-320-100.bin") == less && size(L"dark5-port_h-320-225.bin") < 0);
        CHECK(!loadDark(m.camera, 320, 60, back) && loadDark(m.camera, 320, 150, back) && abs(back.fixed[500] - m.fixed[500]) <= 8);
        if (FILE *f = _wfopen((dir + L"dark5-port_h-320-150.bin").c_str(), L"r+b")) fseek(f, less / 2, SEEK_SET), fwrite("damaged, yes", 1, 12, f), fclose(f);  // no crash; that it isn't noticed is possible
        loadDark(m.camera, 320, 150, back);
        if (FILE *f = _wfopen((dir + L"dark5-port_h-320-150.bin").c_str(), L"wb")) fwrite("PSDP", 1, 4, f), fclose(f);
        CHECK(!loadDark(m.camera, 320, 150, back));
        CHECK(darkState(m.camera, 320, 150) == kDarkDamaged && darkState(m.camera, 320, 60) == kDarkDamaged && darkState(m.camera, 320, 50) == kDarkMissing);
        m.fps = 100; CHECK(saveDark(m)); m.fps = 75, m.bias = true; CHECK(saveDark(m));
        CHECK(darkState(m.camera, 320, 100) == kDarkSaved && darkState(m.camera, 320, 75) == kDarkBias);
        DarkModes q = {{320, 100}, {320, 75}, {320, 60}};
        darkOrder(m.camera, q, {320, 60}); CHECK((q == DarkModes{{320, 60}, {320, 75}, {320, 100}}));  // what is lacking first, and of that the mode in use
        darkOrder(m.camera, q, {320, 100}); CHECK(q.back() == DarkMode(320, 100));
        for (const int kind : {0, 1, 2, 3}) {  // black that is off by a part of a code is found in a picture with dark parts, and light isn't taken for it. 2: blue, with much gain; 3: warm light
            const bool dark = !kind;
            const double off[3] = {0.4, -0.1, kind == 2 ? 2 : kind == 3 ? -2 : 0.6}, find[3] = {dark ? 0.4 : 0, dark ? -0.1 : 0, kind == 2 ? 2.15 : kind == 3 ? 0 : dark ? 0.6 : 0.45};
            Processor p;
            Settings s;
            s.hdr = 0, s.denoise = 0;
            p.configure(320, 240), p.set(s), p.setLift(6), std::fill(p.blackUnsure, p.blackUnsure + 3, 0.75f);
            if (kind == 2) p.blackUnsure[2] = 2.3f;
            std::vector<uint8_t> f(320 * 240), out(320 * 240 * 3);
            uint32_t rnd = 5;
            for (int n = 0; n < 40; n++) {
                for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
                    double noise = 0;
                    for (int k = 0; k < 4; k++) rnd = rnd * 1664525 + 1013904223, noise += (rnd >> 16) / 65536.0 - 0.5;
                    const int c = (y & 1) * 2 + (x & 1), of = c == 1 ? 0 : c == 2 ? 2 : 1;
                    f[y * 320 + x] = Camera::encoded((int)lround((Processor::blackIn / 64.0 + (x / 40 == 3 && dark ? 0 : 4 + x / 40) + off[of] + 2 * noise) * 64));
                }
                p.process(f.data(), Format::RGB24, out.data(), false);
            }
            const auto &got = p.blackOff();
            printf("black of a %s picture off by %.2f %.2f %.2f: found %.2f %.2f %.2f\n", dark ? "dark" : "bright", off[0], off[1], off[2], got[0], got[1], got[2]);
            for (int c = 0; c < 3; c++) CHECK(fabs(got[c] - find[c]) < 0.35 - 0.2 * dark);
        }
        {   // hot pixels take the mean of their colour's neighbours, at the edges the one there is, and only once that has arrived
            DarkMaps hotOnes;
            hotOnes.fixed.assign(64 * 8, 0), hotOnes.fixed[64] = hotOnes.fixed[64 + 20] = hotOnes.fixed[127] = 200 * 64, hotOnes.fixed[64 + 30] = 100 * 64;
            const auto hot = hotPixels(hotOnes);
            std::vector<uint8_t> row(64 * 8, 50);
            row[64] = row[64 + 20] = row[64 + 30] = row[127] = 255, row[64 + 18] = 40, row[64 + 22] = 61;
            size_t at = 0;
            fillHot(row.data(), 64, hot, at, 64 + 22);
            CHECK(hot.size() == 3 && at == 1 && row[64] == 50 && row[64 + 20] == 255);
            fillHot(row.data(), 64, hot, at, 128);
            CHECK(at == 3 && row[64 + 20] == 51 && row[127] == 50 && row[64 + 30] == 255);
        }
        {   // the pattern as the camera's encoder leaves it: none of a fine weak one, all of a strong one and of what a whole block has, and the black is kept
            const int black[4] = {100, -200, 300, 50};
            const double quiet[2] = {0.1, 0.1};
            float steps[2][64];
            for (auto &table : steps) std::fill(table, table + 64, 8.0f);
            auto through = [&](int size, bool whole) {  // what is left of it, in hundredths
                std::vector<int16_t> o(640 * 480);
                auto sign = [&](int x, int y) { return whole ? (x / 32 + y / 8) % 2 * 2 - 1 : (x / 4) % 2 * 2 - 1; };
                for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) o[y * 640 + x] = (int16_t)(black[(y & 1) * 2 + (x & 1)] + size * sign(x, y));
                squeezeDark(o.data(), 640, 480, black, steps, quiet);
                double sum = 0;
                for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) sum += (o[y * 640 + x] - black[(y & 1) * 2 + (x & 1)]) * sign(x, y) / (double)size;
                return (int)lround(sum / (6.4 * 480));
            };
            const int weak = through(16, false), strong = through(3000, false), even = through(16, true);
            printf("dark frames in compressed pictures: %d %% of a weak pattern, %d %% of a strong one, %d %% of the blocks' own\n", weak, strong, even);
            CHECK(weak < 10 && strong > 95 && even > 95);
        }
        printf("dark frames: at most %d/64 of a code off when saved, %d bytes instead of %d\n", off, less, big);
        CHECK(off <= 8 && less < big / 2);
    }
    for (int w : {640, 320}) for (int f : Camera::rates(w)) {  // each mode's, saved with the rate the camera says it has (93 where 90 is asked for), is found again
        DarkMaps m;
        m.camera = L"port_g", m.w = w, m.h = w * 3 / 4, m.fps = Camera::rateFor(w, darkRate(w, f)), m.fixed.assign(w * m.h, (int16_t)(f * 16)), std::fill_n(m.black[0], 4, (int16_t)1168);
        const bool there = saveDark(m) && hasDark(L"port_g", w, f) && loadDark(L"port_g", w, f, m) && m.fixed[5] == f * 16;
        if (!there) printf("dark frames of %d at %d are not found again\n", w, f);
        CHECK(there);
    }
    // The rows that never see light: the camera's own pattern, columns that all cameras share, and noise; 24 frames of it.
    auto rows = [&](int k) {
        std::vector<float> v(640 * 7);
        for (int i = 0; i < 640 * 7; i++) v[i] = sensor[k][i] * 1.2f + sensor[0][i % 640 + 9000] * 2 + noise() * 15 * 64 / 4.9f + i / 640 * 50 + (i == 700 ? 9000 : 0);
        return maskedPattern(v);
    };
    CHECK(whoseMasked(rows(0), L"port_a", &match).empty() && match == 0 && !hasMasked(L"port_a"));
    CHECK(saveMasked(L"port_a", rows(0)) && saveMasked(L"port_b", rows(1)) && hasMasked(L"port_a"));
    CHECK(whoseMasked(rows(0), L"port_b", &match) == L"port_a" && match > 0.4);
    CHECK(whoseMasked(rows(1), L"port_a") == L"port_b" && whoseMasked(rows(1), L"port_c") == L"port_b");
    CHECK(whoseMasked(rows(2), L"port_a", &match).empty() && match < 0.08);
    printf("masked rows: another camera's match by %.4f\n", match);
    CHECK(saveMasked(L"port_d", rows(0)) && whoseMasked(rows(0), L"port_d") == L"port_d" && whoseMasked(rows(0), L"port_a") == L"port_a");  // two names
    // The settings app saves while a program that streams saves and reads: all of it succeeds, and no half files are seen.
    {
        std::atomic<int> failed{0}, torn{0}, busy{2};
        auto writer = [&](int16_t v) {
            DarkMaps m;
            m.camera = L"port_e", m.w = 640, m.h = 480, m.fps = 60, m.fixed.assign(640 * 480, v), std::fill_n(m.black[0], 4, (int16_t)1168);
            for (int i = 0; i < 40; i++) failed += !saveDark(m);
            busy--;
        };
        std::thread a(writer, (int16_t)80), b(writer, (int16_t)144);
        DarkMaps m;
        for (int seen = 0; busy;) if (loadDark(L"port_e", 640, 60, m)) seen++, torn += std::count(m.fixed.begin(), m.fixed.end(), m.fixed[0]) != 640 * 480;
            else torn += seen > 0;
        a.join(), b.join();
        printf("dark frames saved by two at once and read meanwhile: %d saves failed, %d reads\n", failed.load(), torn.load());
        CHECK(!failed && !torn);
    }
    std::vector<int8_t> map((size_t)kPixelLevels * 640 * 480, 3), back;
    map[12345] = -7;
    CHECK(!hasPixels(L"port_a") && !loadPixels(L"port_a", back) && savePixels(L"port_a", map) && hasPixels(L"port_a") && loadPixels(L"port_a", back) && back == map && !hasPixels(L"port_b"));
    CHECK(!savePixels(L"port_b", std::vector<int8_t>(9)));
    // What is remembered. No camera is on these ports, so none of it is ever sure.
    bool sure = true;
    CHECK(cameraOn(L"6&1", &sure) == L"6&1" && !sure);
    rememberCamera(L"6&1", fresh);
    CHECK(cameraOn(L"6&1", &(sure = true)) == fresh && !sure);
    RegDeleteValueW(k, L"port 6&1");
    CHECK(cameraOn(L"6&1") == fresh);  // where the registry can't be written
    for (const wchar_t *bad : {L"..\\..\\x 1 1 1", L"x", L"", L"a/b 1 1 1"}) {
        RegSetValueExW(k, L"port 6&2", 0, REG_SZ, (const BYTE *)bad, (DWORD)(wcslen(bad) + 1) * 2);
        CHECK(cameraOn(L"6&2") == L"6&2");
    }
    const std::wstring lengthy(300, L'a');
    RegSetValueExW(k, L"port 6&2", 0, REG_SZ, (const BYTE *)lengthy.c_str(), 602);
    CHECK(cameraOn(L"6&2") == L"6&2");
    RegCloseKey(k);
    CHECK(cameraNumber(L"x") == 1 && cameraNumber(L"y") == 2 && cameraNumber(L"x") == 1);
    // Names, and whose entry in the programs' lists is whose.
    CHECK(tidyName(L"  My \t desk ") == L"My   desk" && tidyName(L" \n ").empty() && tidyName(L"").empty() && tidyName(std::wstring(60, L'a')).size() == 40);
    CHECK(programName(L"y") == L"PS3 Eye Camera 2 (CeeJay.dk)");
    const std::wstring entry = L"Software\\Classes\\CLSID\\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\\Instance\\PS3 Eye Camera 2";
    wchar_t shown[64];
    DWORD size = sizeof shown;
    auto entryName = [&] { return size = sizeof shown, !RegGetValueW(HKEY_CURRENT_USER, entry.c_str(), L"FriendlyName", RRF_RT_REG_SZ, nullptr, shown, &size) ? std::wstring(shown) : std::wstring(); };
    renameCamera(L"y", L"Desk");
    CHECK(programName(L"y") == L"Desk" && entryName().empty());  // nothing is installed here, so there is no entry to name
    HKEY installed;
    CHECK(!RegCreateKeyExW(own, entry.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &installed, nullptr));  // HKLM and HKCU are the same key here
    RegSetValueExW(installed, L"FriendlyName", 0, REG_SZ, (const BYTE *)L"x", 4);
    renameCamera(L"y", L"Second name");
    CHECK(programName(L"y") == L"Second name" && programName(L"x") == L"PS3 Eye Camera 1 (CeeJay.dk)" && entryName() == L"Second name");
    RegCloseKey(installed);
    renameCamera(L"y", L"");
    CHECK(programName(L"y") == L"PS3 Eye Camera 2 (CeeJay.dk)" && entryName().empty());
    CHECK(entryFor({1, 2}, 1) == 0 && entryFor({1, 2}, 2) == 1 && entryFor({2, 1}, 1) == 1);
    CHECK(entryFor({2}, 1) == -1 && entryFor({1}, 2) == -1 && entryFor({}, 1) == -1);  // the other camera never stands in
    CHECK(entryFor({1003}, 1) == 0 && entryFor({1003}, 2) == -1 && entryFor({1, 1003}, 2) == 1 && entryFor({1005, 2, 1003}, 1) == 2 && entryFor({1007, 1004}, 2) == 0);  // not in the list yet
    CHECK(entryFor({3}, 1) == -1 && entryFor({3}, 3) == 0);
    {  // Many cameras: each has its own number, class and entry, and is found under it whatever the order Windows names them in.
        const std::wstring list = entry.substr(0, entry.rfind(L'\\') + 1);
        std::vector<int> all;
        std::set<std::wstring> classes, keys;
        for (int n = 1; n <= kListed; n++) {
            const std::wstring camera = n == 1 ? L"x" : n == 2 ? L"y" : L"many" + std::to_wstring(n);
            CHECK(cameraNumber(camera) == n && isListed(n) == (n <= kAlways));
            if (n == 1) CHECK(!RegCreateKeyExW(own, (list + entryKey(1)).c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &installed, nullptr) && !RegSetValueExW(installed, L"CLSID", 0, REG_SZ, (const BYTE *)L"first", 12) && !RegCloseKey(installed));
            if (n > kAlways) CHECK(!RegCreateKeyExW(own, (list + entryKey(n)).c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &installed, nullptr) && !RegCloseKey(installed));  // nothing lasting fits in this test's key
            listCamera(camera);
            CHECK(isListed(n));
            wchar_t is[64] = L"", name[64] = L"";
            DWORD a = sizeof is, b = sizeof name;
            if (n > kAlways) CHECK(!RegGetValueW(HKEY_CURRENT_USER, (list + entryKey(n)).c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, is, &a) && entryClass(n) == is &&
                                   !RegGetValueW(HKEY_CURRENT_USER, (list + entryKey(n)).c_str(), L"FriendlyName", RRF_RT_REG_SZ, nullptr, name, &b) && usualName(n) == name);
            all.insert(all.begin() + n / 2, n), classes.insert(entryClass(n)), keys.insert(entryKey(n));
        }
        CHECK((int)classes.size() == kListed && (int)keys.size() == kListed && entryClass(2) == L"{6E2A4C65-7F3B-4E0B-9B52-3D0C2E5A9E01}" && entryClass(16) == L"{6E2A4C8D-7F3B-4E0B-9B52-3D0C2E5A9E01}");
        for (int n = 1; n <= kListed; n++) CHECK(all[entryFor(all, n)] == n);
        listCamera(L"one too many");
        CHECK(cameraNumber(L"one too many") == 17 && !isListed(17));
        renameCamera(L"many4", L"Door"), renameCamera(L"many4", L"");
        CHECK(isListed(4));  // back to its usual name, not gone
        for (int n = 3; n <= kListed; n++) nameEntry(n, L"");
        CHECK(!isListed(3) && !isListed(16));
        RegDeleteKeyW(own, (list + entryKey(1)).c_str());
    }
    {  // a camera goes on where it was when it was last used, in another mode too, and each has its own
        using namespace ps3eye;
        Plain s;
        s.autoExposure = 1, s.hdr = 0, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbAuto, s.lowLatency = 0;
        for (const wchar_t *c : {L"kept_a", L"kept_b"}) saveSettings(s, c);
        const Kept none = keptFor(L"kept_a");
        CHECK(none.light == 0 && none.green == 0 && none.white == 255);
        Kept a, b;
        a.light = 0.02, a.extra = 1.5, a.most = 0.06, a.red = 60, a.green = 128, a.blue = 300, a.black = 20, a.white = 200, a.room = 0.1;
        b.light = 0.001, b.most = 0.06, b.red = 90, b.green = 128, b.blue = 140;
        keep(L"kept_a", a), keep(L"kept_b", b);
        Camera cam;
        Processor p;
        p.configure(640, 480), p.showRows(360);
        FrameTasks tasks(false);
        int black, white;
        tasks.begin(&cam, p, L"kept_a", 640, 60), p.levels(black, white);
        CHECK(black == 20 && white == 200);
        tasks.begin(&cam, p, L"kept_b", 640, 60), p.levels(black, white);  // the first one's are put away again
        CHECK(black == 0 && white == 255);
        tasks.end(p);
        const Kept a2 = keptFor(L"kept_a"), b2 = keptFor(L"kept_b");
        CHECK(fabs(a2.light - 0.02) < 1e-6 && a2.black == 20 && fabs(a2.room - 0.1) < 1e-6 && fabs(a2.blue - 300) < 1 && fabs(b2.light - 0.001) < 1e-6 && b2.white == 255 && fabs(b2.red - 90) < 1);
        AutoControl ac;
        ac.resume(cam, s, a, 640, 120);
        const double rate = 510 * Camera::exactRate(640, 120), gives = ac.sent().lines * gainOf((ac.sent().gain >> 4 & 1) * 16 + (ac.sent().gain >> 5 & 1) * 16 + (ac.sent().gain & 15)) * ac.sent().lift;
        CHECK(fabs(gives / (0.03 * rate) - 1) < 0.03 && ac.sent().blue == 300);
        ac.resume(cam, s, Kept(), 640, 60);
        CHECK(ac.sent().lines < 0 && ac.sent().red < 0);  // nothing of the camera before
        {  // no pattern is the same as one of nothing
            DarkMaps none, zero;
            none.w = zero.w = 320, none.h = zero.h = 240, none.lines = zero.lines = 0;
            for (int c = 0; c < 4; c++) none.black[0][c] = zero.black[0][c] = (int16_t)(1100 + c), none.black[1][c] = zero.black[1][c] = (int16_t)(1300 - c);
            zero.fixed.assign(320 * 240, 0);
            std::vector<int16_t> a(320 * 240), b(320 * 240, 1);
            darkOffsetsFor(none, 40 | 90ull << 8 | 128ull << 16 | 200ull << 24 | 100ull << 32, a.data()), darkOffsetsFor(zero, 40 | 90ull << 8 | 128ull << 16 | 200ull << 24 | 100ull << 32, b.data());
            CHECK(a == b);
        }
        HKEY k;
        CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\PS3 Eye Camera", 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE | KEY_WOW64_64KEY, nullptr, &k, nullptr));
        auto written = [&] { FILETIME t = {}; RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &t); return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime; };
        rememberCamera(L"6&port&a", L"kept_c");
        uint64_t when = written();
        Sleep(30), rememberCamera(L"6&port&a", L"kept_c");
        CHECK(written() == when);  // the same again isn't written
        Sleep(30), rememberCamera(L"6&port&a", L"kept_d");
        CHECK(written() != when);
        for (const wchar_t *bad : {L"", L"x", L"99999999999999999999 1 1 1 0 1 1 1 0 255 0", L"9999999999999999999 nan 1 1 0 1 1 1 0 255 0", L"9999999999999999999 1 1 1 0 1 1 1 0 0 0", L"9999999999999999999 1 1 1 99 1 1 1 0 255 0"}) {
            RegSetValueExW(k, L"last kept_c", 0, REG_SZ, (const BYTE *)bad, (DWORD)(wcslen(bad) + 1) * 2);
            const Kept c = keptFor(L"kept_c");
            CHECK(c.less <= 8 && c.white >= 135 && c.light == c.light);
        }
        for (const wchar_t *good : {L"1 0.02 1 0.1 4 90 128 300 20 200 0.1", L"1 0.02 1 0.1 4 90 128 300 20 200 0.1 2.5"}) {  // before 1.1.47, and since
            RegSetValueExW(k, L"last kept_d", 0, REG_SZ, (const BYTE *)good, (DWORD)(wcslen(good) + 1) * 2);
            const Kept d = keptFor(L"kept_d");
            CHECK(d.light == 0.02 && d.top == (wcslen(good) > 37 ? 2.5 : 1));
        }
        RegCloseKey(k);
    }
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr), RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
    RegCloseKey(own), RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    std::filesystem::remove_all(dir, gone);
    SetEnvironmentVariableW(L"LOCALAPPDATA", was), SetEnvironmentVariableW(L"ProgramData", wasAll);
}

// PS3EYE_CAMERA=N tests the Nth attached camera instead of the first.
static std::vector<std::wstring> testDevices() {
    auto all = ps3eye::listDevices();
    const char *n = getenv("PS3EYE_CAMERA");
    const size_t i = n ? atoi(n) - 1 : 0;
    if (i >= all.size()) return {};
    printf("camera %zu of %zu: %ls\n", i + 1, all.size(), ps3eye::cameraId(all[i]).c_str());
    return {all[i]};
}

// Dark picture figures from n raw frames: mean of the green pixels, percent of pixels at exactly 0, noise over time per
// pixel, the fixed pattern's spread within a colour, the same for whole columns, and how much the frame's mean varies.
struct NoiseStats { double black, zero, noise, pattern, columns, jump; };
static NoiseStats noiseStats(const uint8_t *raw, int w, int h, int n) {
    const int np = w * h, cn = np / 4;
    std::vector<int> sum(np, 0), sq(np, 0);
    double zeros = 0, fm = 0, fs = 0, var = 0;
    for (int f = 0; f < n; f++) {
        const uint8_t *b = raw + (size_t)f * np;
        double t = 0;
        for (int i = 0; i < np; i++) sum[i] += b[i], sq[i] += b[i] * b[i], zeros += !b[i], t += b[i];
        t /= np, fm += t / n, fs += t * t / n;
    }
    for (int i = 0; i < np; i++) { double m = (double)sum[i] / n; var += ((double)sq[i] / n - m * m) * n / (n - 1.0) / np; }
    double black = 0, pat = 0, col = 0;
    for (int c = 0; c < 4; c++) {
        double a = 0, aa = 0, cc = 0;
        for (int x = c & 1; x < w; x += 2) {
            double t = 0;
            for (int y = c >> 1; y < h; y += 2) { double m = (double)sum[(size_t)y * w + x] / n; t += m, aa += m * m / cn; }
            a += t / cn, t /= h / 2, cc += t * t / (w / 2);
        }
        if (c == 0 || c == 3) black += a / 2;
        pat += (aa - a * a) / 4, col += (cc - a * a) / 4;
    }
    pat -= var / n, col -= pat / (h / 2) + var / n / (h / 2);  // less what random noise and single pixels leave in the means
    return {black, 100 * zeros / np / n, sqrt(var), sqrt(fmax(0, pat)), sqrt(fmax(0, col)), sqrt(fmax(0, fs - fm * fm) * n / (n - 1.0))};
}

static void selfTest() {
    ps3eye::Processor::blackIn = ps3eye::kBlackOut;  // for most made-up frames
    ps3eye::Processor::toned = false;
    {  // dark picture figures: known noise, pattern, stripes and level jumps come back
        const int W = 320, H = 240, n = 64;
        std::vector<uint8_t> raw((size_t)W * H * n);
        uint32_t rnd = 5;
        auto gauss = [&] { double t = 0; for (int i = 0; i < 12; i++) rnd = rnd * 1664525 + 1013904223, t += (rnd >> 8) / 16777216.0; return t - 6; };
        std::vector<double> fix(W * H), col(W);
        for (double &v : col) v = 3 * gauss();
        for (int i = 0; i < W * H; i++) fix[i] = 60 + 4 * gauss() + col[i % W];
        for (int f = 0; f < n; f++) {
            const double j = f & 1 ? 1 : -1;
            for (int i = 0; i < W * H; i++) raw[(size_t)f * W * H + i] = (uint8_t)lround(fix[i] + j + 5 * gauss());
        }
        const NoiseStats r = noiseStats(raw.data(), W, H, n);
        CHECK(fabs(r.black - 60) < 1 && r.zero == 0 && fabs(r.noise - sqrt(26.1)) < 0.1 && fabs(r.pattern - 5) < 0.4 && fabs(r.columns - 3) < 0.4 && fabs(r.jump - 1) < 0.05);
    }
    {  // settings saved until 23 December: exposure in steps of two lines, the old gain scale
        HKEY own, k;
        wchar_t name[64];
        swprintf_s(name, L"SOFTWARE\\PS3 Eye Camera self-test %lu", GetCurrentProcessId());
        CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own, nullptr));
        CHECK(!RegCreateKeyExW(own, L"SOFTWARE\\PS3 Eye Camera", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &k, nullptr));
        auto load = [&](const wchar_t *n, DWORD v) {
            RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
            RegOverridePredefKey(HKEY_CURRENT_USER, own);
            const ps3eye::Settings s = ps3eye::loadSettings(L"");
            RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
            return s;
        };
        CHECK(load(L"exposure", 138).exposure == 276 && load(L"gain", 15).gain == 15 && load(L"gain", 16).gain == 32 && load(L"gain", 63).gain == 79);
        CHECK(load(L"contrast", 130).shadows == -30 && load(L"contrast", 0).highlights == -100 && load(L"shadows", 10).shadows == 10);
        CHECK(load(L"gainStep", 20).gain == 20 && load(L"exposureLines", 7).exposure == 7);  // the new names win
        RegCloseKey(k), RegCloseKey(own), RegDeleteTreeW(HKEY_CURRENT_USER, name);
        for (int i = 0; i < 80; i++) CHECK(ps3eye::stepOf(ps3eye::gainOf(i)) == i);
    }
    {  // the map of how much pixels change doesn't show a still scene, though bright parts change more; it shows an odd pixel
        ps3eye::Bias b;
        const int W = 64, H = 64;
        unsigned rnd = 5;
        auto gauss = [&] { double t = 0; for (int i = 0; i < 12; i++) rnd = rnd * 1664525 + 1013904223, t += (rnd >> 8) / 16777216.0; return t - 6; };
        std::vector<uint8_t> f(W * H), bgr;
        for (int n = 0; n < 200; n++) {
            for (int i = 0; i < W * H; i++) {
                const double light = 30 + 3 * (i % W);  // linear, brighter to the right; noise by its root
                f[i] = ps3eye::Camera::encoded((int)lround(64 * (light + sqrt(light) * 0.3 * (i == 2000 ? 4 : 1) * gauss())));
            }
            b.add(f.data(), f.size());
        }
        float usual[3];
        ps3eye::drawVariation(b, W, bgr, usual);
        double side[2] = {};
        for (int i = 0; i < W * H; i++) if (i != 2000) side[i % W >= W / 2] += bgr[i * 3] / (W * H / 2.0);
        const auto sd = b.varies();
        printf("map of the changes: dark half %.0f, bright half %.0f, odd pixel %d\n", side[0], side[1], bgr[2000 * 3]);
        CHECK(sd[10 * W + 60] > 1.3 * sd[10 * W + 2] && fabs(side[0] - 100) < 5 && fabs(side[1] - 100) < 5 && bgr[2000 * 3] == 255);
    }
    {  // every camera has its own settings, its microphones' too, here and in the shared copy
        using namespace ps3eye;
        const std::wstring one = L"6&aa&1&0000", two = L"6&bb&2&0000";
        HKEY own, k, user, all;
        wchar_t name[64];
        swprintf_s(name, L"SOFTWARE\\PS3 Eye Camera self-test %lu", GetCurrentProcessId());
        CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &own, nullptr));
        for (auto r : {std::make_pair(L"user", &user), std::make_pair(L"all", &all)}) CHECK(!RegCreateKeyExW(own, r.first, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, r.second, nullptr));
        CHECK(!RegCreateKeyExW(user, L"SOFTWARE\\PS3 Eye Camera", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &k, nullptr));
        for (const auto &v : {std::pair<const wchar_t *, DWORD>{L"saturation", 77}, {L"micStrength", 33}}) RegSetValueExW(k, v.first, 0, REG_DWORD, (const BYTE *)&v.second, 4);
        RegCloseKey(k);
        RegOverridePredefKey(HKEY_CURRENT_USER, user), RegOverridePredefKey(HKEY_LOCAL_MACHINE, all);
        Settings a = loadSettings(one);
        CHECK(a.saturation == 77 && a.micStrength == 33 && loadSettings(two) == a);  // saved for all before: both start with it
        a.saturation = 120, a.micStrength = 90, a.exposure = 17, saveSettings(a, one);  // the shared copy isn't there yet
        const Settings b = loadSettings(two);
        CHECK(loadSettings(one) == a && b.saturation == 77 && b.micStrength == 33 && loadSettings(L"") == b);
        CHECK(!RegCreateKeyExW(all, L"SOFTWARE\\PS3 Eye Camera", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &k, nullptr));
        setCalibration(kCalRequested, two);
        CHECK(calibration(one) == kCalIdle && calibration(two) == kCalRequested);
        shareSettings();
        uint16_t map[kShadeN], got[kShadeN];
        for (auto &m : map) m = 5000;
        CHECK(!ownShading(one));
        saveShading(map, two);
        CHECK(!ownShading(one) && ownShading(two) && loadShading(got, two) && !memcmp(map, got, sizeof map));
        CHECK(cameraNumber(two) == 1 && cameraNumber(one) == 2 && cameraNumbered(1) == two && cameraNumbered(2) == one && cameraNumbered(3).empty());
        saveSettings(Settings(), two);
        CHECK(loadSettings(one) == a && loadSettings(two) == Settings());  // Defaults: one camera's
        RegOverridePredefKey(HKEY_CURRENT_USER, all);  // what Windows' camera and sound services read
        CHECK(loadSettings(one) == a && loadSettings(two) == Settings() && ownShading(two) && calibration(two) == kCalIdle && cameraNumbered(1) == two);
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr), RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
        RegCloseKey(k), RegCloseKey(user), RegCloseKey(all), RegCloseKey(own), RegDeleteTreeW(HKEY_CURRENT_USER, name);
    }
    {  // Kelvin: 2700 K gives the measured reference; daylight needs less blue and more red
        double k27[3], k65[3], k20[3];
        ps3eye::AutoControl::kelvinGains(2700, k27), ps3eye::AutoControl::kelvinGains(6500, k65), ps3eye::AutoControl::kelvinGains(2000, k20);
        CHECK(fabs(k27[2] - ps3eye::Camera::kMaxBlue) < 1 && fabs(k27[0] / k27[2] - 46 / 255.0) < 0.01 && fabs(k27[1] / k27[2] - 67 / 255.0) < 0.01);
        CHECK(k65[2] / k65[1] < k27[2] / k27[1] && k65[0] / k65[1] > k27[0] / k27[1]);
        CHECK(k65[2] / k65[1] > 1 && k20[2] <= ps3eye::Camera::kMaxBlue + 0.01 && k20[1] >= 255 / 6.0 - 1 && k20[0] > 0);
        int worst = 0;  // the settings app shows automatic's light colour from the (whole-number) gain registers
        for (int k = 2000; k <= 10000; k += 100) {
            double c[3];
            ps3eye::AutoControl::kelvinGains(k, c);
            int back = ps3eye::AutoControl::kelvinOf((int)lround(c[0]), (int)lround(c[1]), (int)lround(c[2]));
            worst = abs(back - k) > worst ? abs(back - k) : worst;
        }
        printf("Kelvin from gains: off by at most %d K\n", worst);
        CHECK(worst <= 300 && ps3eye::AutoControl::kelvinOf(46, 67, 255) == 2700);
    }
    for (int lamp : {0, 2, 3, 7}) {  // two exposures in turn only while something is brighter than white, no further apart than that takes, and automatic exposure stays put
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = s.hdr = 1, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        std::vector<uint8_t> f(640 * 480);
        int changes = 0, turns = 0, first = -1;
        const double bright = 240;  // white
        for (int i = 0; i < 1500; i++) {
            const Camera::AutoValues v = ac.sent();
            const double gain = v.lines < 0 ? 1 : gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15)), all = v.lines < 0 ? 255 : v.lines * gain;
            Camera::Live l = {v.lines, 0, 128, 128, 128, v.lift};
            if (v.less) l.turn = i & 1 ? Camera::kShort : Camera::kLong, l.light = (float)(i & 1 ? 1.0 / v.less : (std::max)(1.0, 508 / all)), l.own = (float)(std::max)(1.0, all / 508 / v.less);
            for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) {  // a wall, and from halfway on a window, `lamp` times white
                const double q = Processor::blackIn / 64.0 + (lamp && i > 700 && y < 60 && x < 200 ? lamp * bright : (0.1 + 0.4 * x / 640) * all) * l.light;
                f[y * 640 + x] = q >= 256 ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, 60, cam, s, &l);
            if (first < 0 && !ac.sent().less) first = i;
            if (i > 1300) changes += memcmp(&v, &ac.sent(), sizeof v) != 0, turns += v.less > 0;
        }
        const Camera::AutoValues v = ac.sent();
        printf("two exposures, a window of %d times white: the darker one %d times after frame 1300, %d changes; one is enough from frame %d on; %d lines, gain 0x%02X, lift %.2f\n", lamp, v.less, changes, first, v.lines, v.gain, v.lift);
        CHECK(first > 0 && first < 400 && turns == (lamp ? 199 : 0) && changes == 0 && v.less == (lamp ? lamp + 1 : 0));
    }
    for (int ms = 5; ms <= 110; ms++) {  // a program that takes the newest frame when it has time gets both kinds of two exposures in turn, at any speed
        ps3eye::BothKinds kinds;
        uint64_t last[2] = {1, 2}, oldest = 0;
        double free = 0;
        for (uint64_t id = 3; id < 2000; id++) {  // 60 fps
            const double at = id * 1000 / 60.0;
            if (at + 1000 / 60.0 <= free || !kinds.suits(id)) continue;  // a newer one is there by then
            kinds.taken(id), last[id % 2] = id, free = (std::max)(free, at) + ms;
            oldest = (std::max)(oldest, id - last[id % 2 ^ 1]);
        }
        CHECK(oldest < 30);  // Processor::beginMerge
    }
    {  // Something moves fast: the exposure gets shorter and the gain makes up for it, in good light only, and only then.
        using namespace ps3eye;
        unsigned seed = 7;
        auto rnd = [&] { seed = seed * 1664525 + 1013904223; return (seed >> 8) / 16777216.0; };
        std::vector<double> tex(1024 * 480);  // blotches of 32 pixels
        for (int y = 0; y < 480; y++) for (int x = 0; x < 1024; x++) if (!(x % 32) && !(y % 32)) tex[y * 1024 + x] = rnd();
        for (int y = 0; y < 480; y++) for (int x = 0; x < 1024; x++) tex[y * 1024 + x] = tex[(y & ~31) * 1024 + (x & ~31)];
        // what: 0 nothing moves, 1 a box of 200 x 200 moves, 2 it only flickers, 3 lamp bands over all. noise in codes.
        auto draw = [&](std::vector<uint8_t> &f, int i, int what, double speed, double level, double noise) {
            const double flash = 1 + 0.4 * sin(i * 1.9);
            for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) {
                const bool box = x >= 220 && x < 420 && y >= 140 && y < 340 && what;
                double v = level * (0.4 + 0.6 * tex[y * 1024 + x + (box ? (int)(i * speed) % 380 : 0)]);
                if (what == 2 && box) v *= flash;
                if (what == 3) v *= 1 + 0.15 * sin(y / 25.0 + i * 2.1), v *= box ? 1 : 1;
                f[y * 640 + x] = (uint8_t)fmin(fmax(v + 8 + noise * (rnd() + rnd() + rnd() + rnd() - 2) * 1.7, 0), 255);
            }
        };
        std::vector<uint8_t> f(640 * 480);
        double got[4] = {}, moved[3] = {};
        for (int what : {0, 2, 3}) {
            Motion m;
            for (int i = 0; i < 40; i++) draw(f, i, what, 0, 130, 6), got[what] = fmax(got[what], m.frame(f.data(), 640, 480, 1));
        }
        for (int k = 0; k < 3; k++) {
            Motion m;
            const double by[] = {8, 20, 45};
            double sum = 0;
            for (int i = 0; i < 9; i++) { draw(f, i, 1, by[k], 130, 6); const double g = m.frame(f.data(), 640, 480, 1); if (i) sum += g; }
            moved[k] = sum;  // 8 pairs, in cells of 8 pixels: so in pixels a frame
        }
        printf("movement: %.1f, %.1f and %.1f pixels a frame where it is 8, 20 and 45; %.1f where nothing moves, %.1f a flickering screen, %.1f lamp bands\n", moved[0], moved[1], moved[2], got[0] * 8, got[2] * 8, got[3] * 8);
        CHECK(fabs(moved[0] - 8) < 3 && fabs(moved[1] - 20) < 5 && fabs(moved[2] - 45) < 6 && !got[0] && !got[2] && !got[3]);
        for (int kind : {0, 1, 2, 3}) {  // good light at 30 fps; dim light; two exposures; switched off
            Camera cam;
            AutoControl ac;
            Plain s;
            s.autoExposure = s.quick = 1, s.hdr = kind == 2, s.antiFlicker = kFlicker50, s.flickerSoft = 1, s.whiteBalance = kWbManual, s.lowLatency = 0;
            if (kind == 3) s.quick = 0;
            int before = 0, during = 0, after = 0, gain = 0, late = -1, steps = 0;
            double light[2] = {}, worst = 0;
            for (int i = 0; i < 300; i++) {
                const Camera::AutoValues v = ac.sent();
                const double g = v.lines < 0 ? 1 : gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15)), all = v.lines < 0 ? 255 : v.lines * g * v.lift;
                Camera::Live l = {v.lines, v.lines < 0 ? 0 : stepOf(g), 128, 128, 128, v.lift};
                if (kind == 2) l.turn = i & 1 ? Camera::kShort : Camera::kLong;
                draw(f, i, i >= 120 && i < 200, 20, fmin((kind == 1 ? 0.02 : 0.34) * (v.lines < 0 ? 255 : v.lines * g), 240), 2 * g);
                ac.frame(f.data(), 640, 480, 30, cam, s, &l);
                if (i == 119) before = v.lines, light[0] = all;
                if (i > 120 && late < 0 && v.lines < before * 0.9) late = i - 120;
                if (i == 199) during = v.lines, gain = l.gain, light[1] = all;
                if (i > 100) steps += v.lines != ac.sent().lines, worst = fmax(worst, fabs(log(all / light[0])) * (i > 119));
                after = v.lines;
            }
            printf("%s: %d lines, %d while something moves (%d frames later, gain %.1f), then %d; %d changes, light within %.0f %%\n", kind == 0 ? "good light" : kind == 1 ? "dim light" : kind == 2 ? "two exposures" : "switched off", before, during, late, gainOf(gain), after, steps, 100 * worst);
            CHECK(kind ? during == before : during < before * 0.6 && late <= 5 && after == before && steps <= 4 && worst < 0.1);
        }
    }
    {  // A dark object before a sunlit window (a third of the picture, 1 to 8 times what fills a pixel in a whole frame) and
        // clouds that change the light by a third: two exposures all the time, the object isn't left in the dark, and the exposure glides.
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = s.hdr = 1, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        std::vector<uint8_t> f(640 * 480);
        int off = 0, least = 508;
        double dark = 0, had = 0, jump = 0;
        for (int i = 0; i < 1800; i++) {
            const Camera::AutoValues v = ac.sent();
            if (i > 300) jump = (std::max)(jump, fabs(log(v.lines * v.lift / had)));
            had = v.lines * v.lift;
            const double all = v.lines < 0 ? 255 : v.lines, sun = 1 + 0.33 * sin(i / 60.0);
            Camera::Live l = {v.lines, 0, 128, 128, 128, v.lift};
            const bool brief = i & 1;
            if (v.less) l.turn = brief ? Camera::kShort : Camera::kLong, l.light = (float)(brief ? 1.0 / v.less : 508 / all);
            for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) {  // what rawStats looks at
                const double q = Processor::blackIn / 64.0 + sun * (y < 160 ? 0.5 * pow(8, x / 640.0) : 0.03 + 0.2 * x / 640) * all * l.light;
                f[y * 640 + x] = f[(y + 1) * 640 + x] = q >= 256 ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, 60, cam, s, &l);
            if (i > 300) off += !v.less || v.lines < 508 / 16, least = (std::min)(least, v.lines), dark += Camera::encodedAt(Processor::blackIn / 64.0 + sun * 0.13 * all) / 1499;
        }
        printf("a dark object before a sunlit window: one exposure in %d of 1499 frames, at least %d lines, object at %.0f, steps of up to %.1f %%\n", off, least, dark, 100 * jump);
        CHECK(!off && dark > 60 && jump < 0.03);
    }
    for (int kind : {0, 1, 2, 3}) {  // two exposures at 20 fps, where the long one is much too long: not for a lamp in lit surroundings, but for a window; and at 60 and 25 fps for the lamp too
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = s.hdr = 1, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        const int fps = kind == 2 ? 60 : kind == 3 ? 25 : 20;
        std::vector<uint8_t> f(640 * 480);
        int changes = 0, turns = 0;
        for (int i = 0; i < 1200; i++) {
            const Camera::AutoValues v = ac.sent();
            const double gain = v.lines < 0 ? 1 : gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15)), all = v.lines < 0 ? 255 : v.lines * gain;
            Camera::Live l = {v.lines, v.lines < 0 ? 0 : stepOf(gain), 128, 128, 128, v.lift};
            if (v.less) l.turn = i & 1 ? Camera::kShort : Camera::kLong, l.light = (float)(i & 1 ? 1.0 / v.less : (std::max)(1.0, 508 / all));
            for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) {  // what rawStats looks at
                const double r2 = (x - 320.0) * (x - 320) + (y - 200.0) * (y - 200), lit = kind == 1 ? (y < 160 ? 0.5 * pow(8, x / 640.0) : 0.1 + 0.2 * x / 640) : 0.15 + 0.2 * x / 640 + 3000 / (r2 + 200);
                const double q = Processor::blackIn / 64.0 + lit * all * l.light * 60 / fps / (kind == 1 ? 6 : 2);
                f[y * 640 + x] = f[(y + 1) * 640 + x] = q >= 256 ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, fps, cam, s, &l);
            if (i > 900) changes += memcmp(&v, &ac.sent(), sizeof v) != 0, turns += v.less > 0;
        }
        printf("two exposures at %d fps, %s: in %d of 299 frames, %d changes, %d lines\n", fps, kind == 1 ? "a window" : "a lamp", turns, changes, ac.sent().lines);
        CHECK(turns == (kind ? 299 : 0) && !changes);
    }
    for (double base : {0.07, 0.085, 0.1}) {  // at 120 fps some pixels burn out below white: two exposures must not go on and off for ever
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = s.hdr = 1, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        std::vector<uint8_t> f(640 * 480);
        int switches = 0;
        for (int i = 0; i < 900; i++) {
            const Camera::AutoValues v = ac.sent();
            const double gain = v.lines < 0 ? 1 : gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15)), all = v.lines < 0 ? 255 : v.lines * gain, full = 0.7 * 256;
            Camera::Live l = {v.lines, v.lines < 0 ? 0 : stepOf(gain), 128, 128, 128, v.lift};
            if (v.less) l.turn = i & 1 ? Camera::kShort : Camera::kLong, l.light = (float)(i & 1 ? 1.0 / v.less : (std::max)(1.0, 508 / all));
            for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) {
                const double q = Processor::blackIn / 64.0 + (x < 40 ? full * 12 * base / 508 : base * (0.5 + x / 1280.0)) * all * l.light;
                f[y * 640 + x] = f[(y + 1) * 640 + x] = q >= full ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, 120, cam, s, &l);
            if (i > 350) switches += !v.less != !ac.sent().less;
        }
        printf("two exposures at 120 fps, light %.3f: %d switches\n", base, switches);
        CHECK(switches <= 1);
    }
    {  // the darker of two exposures has its black a little too high, and some of the longer ones are dropped: the exposure must not follow the darker one
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = s.hdr = 1, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        std::vector<uint8_t> f(640 * 480);
        double low = 1e9, high = 0;
        for (int i = 0; i < 900; i++) {
            const Camera::AutoValues v = ac.sent();
            const double gain = v.lines < 0 ? 1 : gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15)), all = v.lines < 0 ? 255 : v.lines * gain;
            Camera::Live l = {v.lines, v.lines < 0 ? 0 : stepOf(gain), 128, 128, 128, v.lift};
            if (v.less) l.turn = i & 1 ? Camera::kShort : Camera::kLong, l.light = (float)(i & 1 ? 1.0 / v.less : (std::max)(1.0, 508 / all));
            if (l.turn == Camera::kLong && i / 2 % 5 == 2) continue;
            for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) {
                const double q = Processor::blackIn / 64.0 + 3 * (l.turn == Camera::kShort) + (x < 40 ? 2 : 0.05 * (0.5 + x / 1280.0)) * all * l.light;
                f[y * 640 + x] = f[(y + 1) * 640 + x] = q >= 256 ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, 120, cam, s, &l);
            if (i > 300) low = (std::min)(low, all * v.lift), high = (std::max)(high, all * v.lift);
        }
        printf("two exposures, longer ones dropped: light from %.0f to %.0f\n", low, high);
        CHECK(ac.sent().less && low > 780 && high < 870);  // 826 with none dropped; 350 before December 30
    }
    for (int fps : {60, 3}) {  // white balance ends within 1 % of grey, wherever it starts, and then holds still
        using namespace ps3eye;
        for (double start : {1.3, 1.03, 0.97}) {
            Camera cam;
            AutoControl ac;
            Plain s;
            s.autoExposure = 0, s.hdr = 0, s.whiteBalance = kWbAuto;
            Kept k;
            k.red = 100 * start, k.green = 128, k.blue = 200 / start;
            ac.resume(cam, s, k, 640, fps);
            std::vector<uint8_t> f(640 * 480);
            Camera::AutoValues was[3] = {ac.sent(), ac.sent(), ac.sent()};
            uint32_t rnd = 1;
            int changes = 0;
            for (int i = 0; i < 160; i++) {
                const Camera::AutoValues v = was[i % 3];  // it takes three frames until a change shows
                const Camera::Live l = {200, 0, v.red, v.green, v.blue, 1};
                rnd = rnd * 1664525 + 1013904223;
                const double odd = 1 + 0.006 * ((rnd >> 16 & 255) / 127.5 - 1);  // a frame's own error
                for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) for (int r = 0; r < 2; r++) {
                    const double g = 30 + 60.0 * x / 640, c = r == (x & 1) ? v.green / 128.0 : r ? v.blue / 200.0 / odd : v.red / 100.0 * odd;
                    f[(y + r) * 640 + x] = (uint8_t)lround(Camera::encodedAt(Processor::blackIn / 64.0 + g * c));
                }
                was[i % 3] = ac.sent();
                ac.frame(f.data(), 640, 480, fps, cam, s, &l);
                if (i > 110) changes += ac.sent().red != was[i % 3].red || ac.sent().blue != was[i % 3].blue;
            }
            const Camera::AutoValues v = ac.sent();
            const double red = v.red / 100.0 * 128 / v.green - 1, blue = v.blue / 200.0 * 128 / v.green - 1;
            printf("white balance at %d fps from %.0f %% off: red %+.1f %%, blue %+.1f %% after 160 frames, %d late changes\n", fps, 100 * (start - 1), 100 * red, 100 * blue, changes);
            CHECK(fabs(red) < 0.02 && fabs(blue) < 0.02 && changes <= 2);
        }
    }
    for (int kind : {0, 1, 2, 3}) {  // automatic exposure follows clouds and dusk without lagging, gets to a lamp switched on at once, and lets one flash pass
        using namespace ps3eye;
        Camera cam;
        AutoControl ac;
        Plain s;
        s.autoExposure = 1, s.hdr = 0, s.antiFlicker = kFlickerOff, s.whiteBalance = kWbManual, s.lowLatency = 0;
        std::vector<uint8_t> f(640 * 480);
        std::vector<Camera::AutoValues> asked;
        uint32_t rnd = 1;
        double want = 0, off = 0, late = 0;
        for (int i = 0; i < 60 * 14; i++) {
            const double t = i / 60.0, sun = kind == 0 ? 1 + 0.33 * sin(t) : kind == 1 ? exp(-0.05 * (std::max)(t - 5, 0.0)) : kind == 2 ? (t < 5 ? 1 : 4) : i == 480 ? 3 : 1;
            asked.push_back(ac.sent());
            const Camera::AutoValues v = asked[(std::max)(i - 3, 0)];  // it takes three frames until a change shows
            const int gain = v.lines < 0 ? 0 : (v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15);
            const Camera::Live l = {v.lines, gain, 128, 128, 128, v.lift};
            const double all = v.lines < 0 ? 255 : v.lines * gainOf(gain);
            rnd = rnd * 1664525 + 1013904223;
            const double noisy = sun * (1 + 0.034 * ((rnd >> 16 & 255) / 127.5 - 1));
            for (int y = 0; y < 480; y += 8) for (int x = 0; x < 640; x++) {
                const double q = Processor::blackIn / 64.0 + noisy * (0.05 + 0.4 * x / 640) * all;
                f[y * 640 + x] = f[(y + 1) * 640 + x] = q >= 256 ? 255 : (uint8_t)lround(Camera::encodedAt(q));
            }
            ac.frame(f.data(), 640, 480, 60, cam, s, &l);
            const double is = log(all * v.lift * (kind == 3 ? 1 : sun));
            if (i >= 240 && i < 300) want += is / 60;
            if (i >= 300) off += fabs(is - want) / 540;
            if (i >= 300 && fabs(is - want) > 0.12) late = t - 5;
        }
        printf("automatic exposure, %s: off by %.1f %% on average, by more than 12 %% until %.2f s\n", kind == 0 ? "clouds" : kind == 1 ? "dusk" : kind == 2 ? "a lamp switched on" : "a flash", 100 * off, late);
        CHECK(off < (kind == 3 ? 0.005 : 0.06) && late < (kind == 2 ? 1 : 0.01));
    }
    {  // automatic exposure uses the room up to white where it needs no gain, by whole cycles of the light, and then stays put
        using namespace ps3eye;
        struct Case { const char *name; double low, high, lamp; int fps, flicker, least, most, curve; };  // light per line, share of it blown out, how small the bright part is. It holds within 6 % of the wanted code: up to 370 lines for 2x
        for (const Case &c : {Case{"room up to the longest exposure", 0.02, 0.17, 0, 60, kFlickerOff, 506, 508}, {"even scene: 2x", 0.06, 0.24, 0, 60, kFlickerOff, 300, 370}, {"up to white", 0.05, 1.2, 0, 60, kFlickerOff, 100, 250, 6},
                              {"even scene with a lamp: no extra", 0.06, 0.24, 0.02, 60, kFlickerOff, 100, 200}, {"50 Hz light, 60 fps", 0.05, 0.2, 0, 60, kFlicker50, 306, 306},
                              {"50 Hz light, 30 fps", 0.05, 0.2, 0, 30, kFlicker50, 306, 306}, {"the same, brighter", 0.1, 0.4, 0, 30, kFlicker50, 153, 153}, {"dark", 0.002, 0.008, 0, 60, kFlickerOff, 508, 508}}) {
            Camera cam;
            AutoControl ac;
            Plain s;
            s.autoExposure = 1, s.antiFlicker = c.flicker, s.flickerSoft = 0, s.whiteBalance = kWbManual, s.lowLatency = 0;
            std::vector<uint8_t> f(640 * 480);
            int changes = 0, top = 0, clipped = 0;
            Camera::Live l = {};
            for (int i = 0; i < 30 * 300; i++) {
                const Camera::AutoValues v = ac.sent();
                if (i % 30 == 0) {  // it takes up to 30 frames until a change shows
                    l = {v.lines, (v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15), 128, 128, 128, v.lift};
                    const double e = v.lines < 0 ? 255 : v.lines * gainOf((v.gain >> 4 & 1) * 16 + (v.gain >> 5 & 1) * 16 + (v.gain & 15));
                    top = clipped = 0;
                    for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) {
                        const bool lamp = x < 640 * c.lamp;
                        const double q = 16 + (lamp ? 100 : c.low + (c.high - c.low) * pow((x / 2 * 2) / 640.0, c.curve ? c.curve : 1)) * e;
                        const int code = q >= 256 ? 255 : (int)lround(Camera::encodedAt(q));
                        f[y * 640 + x] = (uint8_t)code, clipped += !lamp && code >= 250;
                        if (!lamp && code > top) top = code;
                    }
                }
                ac.frame(f.data(), 640, 480, c.fps, cam, s, &l);
                if (i > 30 * 200) changes += memcmp(&v, &ac.sent(), sizeof v) != 0;
            }
            const Camera::AutoValues v = ac.sent();
            printf("auto exposure, %s: %d lines, gain 0x%02X, lift %.2f, brightest %d\n", c.name, v.lines, v.gain, v.lift, top);
            CHECK(!changes && !clipped && v.lines >= c.least && v.lines <= c.most && (c.low < 0.01 || ((c.flicker || !v.gain || v.lines >= 506) && v.lift == 1)));
        }
    }
    {  // the reserve above white: green still ends at white (a pixel holds at most twice what gain 128 shows), and dark tones stay
        using namespace ps3eye;
        for (int g : {128, 111, 67, 40}) {
            const double r = Camera::reserveOf(g);
            CHECK(r >= 1 && r <= 2 && (r == 1 || g / r * 4 >= 255));
            uint8_t with[4096], one[4096];
            Processor::liftCurve(r, with), Processor::liftCurve(1, one);
            auto at = [&](double linear) { return (int)lround(Camera::encodedAt(linear) * 16); };
            const double black = Processor::blackIn / 64.0;
            CHECK(with[4095] == 255 && abs(with[at(black + 20 / r)] - one[at(black + 20)]) < 6 && (r == 1 || with[at(black + 239 / r)] < 250));
        }
        // Red (odd columns of even rows) at its most follows green, also in pieces as they come over USB; the rest stays as it is.
        const int w = 16, h = 4;
        std::vector<uint8_t> a(w * h), b;
        for (int i = 0; i < w * h; i++) a[i] = (uint8_t)(i / w % 2 == 0 && i % 2 ? (std::min)(i % w * 20, 200) : 60 + i % w * 13);  // green 60 to 255
        b = a;
        Camera::followGreen(a.data(), w, 0, w * h, 200, 256);
        for (uint32_t from = 0, n = 1; from < b.size(); n = n % 7 + 3) {
            const uint32_t got = (std::min)(from + n, (uint32_t)b.size()), to = got % w ? got - 1 : got;
            if (to > from) Camera::followGreen(b.data(), w, from, to, 200, 256);
            from = (std::max)(from, to);
        }
        CHECK(a == b);
        for (int i = 0; i < w * h; i++) {
            const int x = i % w, was = i / w % 2 == 0 && x % 2 ? (std::min)(x * 20, 200) : 60 + x * 13;
            const int want = i / w % 2 == 0 && x % 2 && was >= 200 ? (std::max)(was, x == w - 1 ? 60 + (x - 1) * 13 : 60 + x * 13) : was;
            CHECK(a[i] == want);
        }
    }
    {  // picture adjustments: contrast keeps black and white, stays in order, and is steeper (or flatter) in the middle
        using ps3eye::Settings;
        Plain s;
        uint8_t up[3][256], down[3][256], flat[3][256], l[3][256];
        ps3eye::Processor::curve(s, flat);
        s.contrast = 150, ps3eye::linkTone(s, &Settings::contrast), ps3eye::Processor::curve(s, up);
        CHECK(s.shadows == -50 && s.highlights == 50);
        s.adjust = 0, ps3eye::Processor::curve(s, l);
        CHECK(!memcmp(l, flat, sizeof l));  // switched off: no change
        s.adjust = 1, s.contrast = 50, ps3eye::linkTone(s, &Settings::contrast), ps3eye::Processor::curve(s, down);
        for (int c = 0; c < 3; c++) {
            for (int i = 1; i < 256; i++) CHECK(up[c][i] >= up[c][i - 1] && down[c][i] >= down[c][i - 1] && flat[c][i] == i);
            CHECK(up[c][0] == 0 && up[c][255] == 255 && down[c][0] == 0 && down[c][255] == 255);
            CHECK(up[c][140] - up[c][116] > 32 && down[c][140] - down[c][116] < 16 && up[c][64] < 64 && down[c][64] > 64);
        }
        s = Settings(), s.contrast = 200, ps3eye::linkTone(s, &Settings::contrast), ps3eye::Processor::curve(s, l);
        CHECK(s.shadows == -100 && s.highlights == 100 && l[1][0] == 0 && l[1][255] == 255 && l[1][140] - l[1][116] > 42 && l[1][64] < up[1][64]);
        s.pivot = 40, ps3eye::linkTone(s, &Settings::pivot), ps3eye::Processor::curve(s, l);
        CHECK(s.shadows == -100 && abs(l[1][153] - 153) <= 14);  // at the end of the sliders the pivot is only roughly kept
        s = Settings(), s.contrast = 120, s.pivot = 60, ps3eye::linkTone(s, &Settings::pivot), ps3eye::Processor::curve(s, l);
        CHECK(abs(l[1][102] - 102) <= 1 && l[1][60] < 60 && l[1][180] > 180);  // the tone at 40 % stays; a higher pivot is brighter
        const int was = s.contrast;
        s.contrast = s.pivot = 50, ps3eye::linkTone(s, &Settings::shadows);  // and back from shadows and highlights
        CHECK(abs(s.contrast - was) <= 1 && abs(s.pivot - 60) <= 1);
        for (int v = 0; v < 64; v++) {  // every extreme together: still in order
            auto end = [&](int bit) { return v >> bit & 1 ? 100 : -100; };
            s = Settings(), s.shadows = end(0), s.highlights = end(1), s.warmth = end(2) / 2, s.tint = end(3) / 2, s.gamma = v & 16 ? 200 : 50, s.brightness = end(5);
            ps3eye::Processor::curve(s, l);
            for (int c = 0; c < 3; c++) for (int i = 1; i < 256; i++) CHECK(l[c][i] >= l[c][i - 1]);
        }
        s = Settings(), s.warmth = 25, ps3eye::Processor::curve(s, l);
        CHECK(l[0][128] == 128 && l[1][128] < 128 && l[2][128] < l[1][128]);
        s.warmth = 0, s.tint = 25, ps3eye::Processor::curve(s, l);
        CHECK(l[1][128] == 128 && l[0][128] < 128 && l[0][128] == l[2][128]);
    }
    {  // the automatic noise filter says how strong it is: more in the dark
        using namespace ps3eye;
        int strong[2];
        for (int dark : {0, 1}) {
            Plain s;
            s.denoise = 1, s.denoiseAuto = 1, s.adjust = 0;
            Processor p;
            p.configure(640, 480), p.set(s), p.setLift(1);
            std::vector<uint8_t> bay(640 * 480), out(640 * 480 * 3);
            uint32_t rnd = 1;
            for (int f = 0; f < 12; f++) {
                for (uint8_t &v : bay) rnd = rnd * 1664525 + 1013904223, v = (uint8_t)((dark ? 70 : 160) + (int)(rnd >> 24) % (dark ? 13 : 3));
                p.begin(Format::RGB24, out.data(), false, f + 1), p.rows(bay.data(), 480);
            }
            strong[dark] = p.strength();
        }
        printf("automatic noise filter: strength %d in good light, %d in the dark\n", strong[0], strong[1]);
        CHECK(strong[0] > 0 && strong[1] > strong[0] + 10 && strong[1] <= 100);
    }
    {  // what the camera gives is counted before the adjustments
        using namespace ps3eye;
        static uint32_t given[2][3][256];
        std::vector<uint8_t> bay(640 * 480), out[2];
        for (int i = 0; i < 640 * 480; i++) bay[i] = (uint8_t)(40 + i % 640 / 4);
        for (int k = 0; k < 2; k++) {
            Plain s;
            s.denoise = 0, s.contrast = k ? 180 : 100, linkTone(s, &Settings::contrast), s.saturation = k ? 150 : 100;
            Processor p;
            p.configure(640, 480), p.set(s), p.setLift(1), out[k].resize(640 * 480 * 3);
            p.begin(Format::RGB24, out[k].data(), false, 1), p.rows(bay.data(), 480);
            memcpy(given[k], p.given(), sizeof given[k]);
        }
        uint64_t all = 0;
        for (uint32_t n : given[0][1]) all += n;
        CHECK(!memcmp(given[0], given[1], sizeof given[0]) && out[0] != out[1] && all == 640 * 480 / 16);
    }
    {  // levels: by hand, and found by themselves
        using namespace ps3eye;
        Plain s;
        uint8_t l[3][256];
        Processor::toned = true;  // the camera look: grey stays, black is deeper, always in order, also with levels
        for (int percent : {0, 50, 100, 150, 200}) for (int black : {0, 40}) {
            s = Plain(), s.tone = percent, s.blackPoint = black, Processor::curve(s, l);
            for (int i = 1; i < 256; i++) CHECK(l[1][i] >= l[1][i - 1]);
            CHECK(l[1][0] == 0 && l[1][255] == 255);
            if (!percent && !black) for (int i = 0; i < 256; i++) CHECK(l[1][i] == i);
            if (percent == 100 && !black) CHECK(l[1][118] == 118 && l[1][9] <= 3 && l[1][163] == 172 && l[1][140] - l[1][96] > 48);
        }
        s = Plain();
        Processor::toned = false;
        s.blackPoint = 50, s.whitePoint = 200, Processor::curve(s, l);
        CHECK(l[1][50] == 0 && l[1][20] == 0 && l[1][200] == 255 && l[1][230] == 255 && abs(l[0][125] - 128) <= 1);
        for (int i = 1; i < 256; i++) CHECK(l[2][i] >= l[2][i - 1]);
        s.adjust = 0, Processor::curve(s, l);
        CHECK(l[1][50] == 50 && l[1][200] == 200);
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        auto range = [&](int from, int to, int shift, bool automatic, int frames, Processor &p, int &black, int &white, int &least, int &most) {
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) bay[y * W + x] = (uint8_t)(from + (to - from) * (x / 2) / (W / 2 - 1) + (y & 1 && !(x & 1) ? shift : 0));  // blue differs
            Plain a;
            a.shading = 0, a.autoLevels = automatic;
            p.set(a);
            for (int f = 0; f < frames; f++) p.process(bay.data(), Format::RGB24, out.data(), false);
            p.levels(black, white), least = 255, most = 0;
            for (uint8_t v : out) least = (std::min)(least, (int)v), most = (std::max)(most, (int)v);
        };
        struct { const char *name; int from, to, shift; } cases[] = {{"flat", 90, 200, 0}, {"flat, bluish", 90, 180, 15}, {"very flat", 120, 140, 0}, {"full", 0, 255, 0}, {"dark", 20, 40, 0}, {"bright", 200, 250, 0}};
        for (const auto &c : cases) {
            Processor p;
            p.configure(W, H);
            int b0, w0, lo0, hi0, b, w, lo, hi, b2, w2, lo2, hi2;
            range(c.from, c.to, c.shift, false, 1, p, b0, w0, lo0, hi0);
            CHECK(b0 == 0 && w0 == 255);
            range(c.from, c.to, c.shift, true, 400, p, b, w, lo, hi);
            printf("levels, %s: %d to %d -> black %d, white %d: %d to %d\n", c.name, lo0, hi0, b, w, lo, hi);
            const double gain = 255.0 / (w - b);
            CHECK(gain < 2.56 && b >= 0 && b <= 120 && w >= 135 && w <= 255);
            if (hi0 - lo0 >= 102 && hi0 < 250) CHECK(lo <= 4 && hi >= 251 && lo0 >= b - 1 && hi0 <= w + 1);  // all of the range, and next to nothing cut off
            if (hi0 - lo0 > 240) CHECK(b <= 12 && w == 255);
            if (hi0 - lo0 < 102) CHECK(gain > 1.9 && lo > 0 && hi < 255);  // held back
            if (c.from == 90 && !c.shift) {  // one per cent of the picture has no blue at all: black stays with the dark parts
                for (int y = 101; y < 117; y += 2) for (int x = 300; x < 428; x += 2) bay[y * W + x] = 0;
                for (int f = 0; f < 200; f++) p.process(bay.data(), Format::RGB24, out.data(), false);
                p.levels(b2, w2);
                CHECK(abs(b2 - b) <= 3 && abs(w2 - w) <= 1);
            }
            range(0, 255, 0, true, 60, p, b2, w2, lo2, hi2);  // a lamp comes on: back within a second
            CHECK(b2 <= 12 && w2 >= 254);
        }
    }
    {  // saturation gives the same colour in every format (until 23 December YUV formats got it twice)
        const int w = 64, h = 48;
        std::vector<uint8_t> bay(w * h), rgb(w * h * 3), yuv(w * h * 3 / 2);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) bay[y * w + x] = (uint8_t)(y & 1 ? (x & 1 ? 110 : 90) : (x & 1 ? 130 : 110));  // GRBG: 130, 110, 90
        Plain s;
        s.denoise = s.shading = 0, s.saturation = 180;
        ps3eye::Processor p;
        p.configure(w, h), p.set(s);
        p.process(bay.data(), Format::RGB24, rgb.data(), false), p.process(bay.data(), Format::I420, yuv.data(), false);
        const uint8_t *o = &rgb[(24 * w + 32) * 3];
        const double r = o[2], g = o[1], b = o[0], u = yuv[w * h + 12 * w / 2 + 16], v = yuv[w * h * 5 / 4 + 12 * w / 2 + 16];
        printf("saturation 180: %.0f %.0f %.0f, U %.0f V %.0f\n", r, g, b, u, v);
        CHECK(r > 140 && b < 80 && fabs(u - 128 - (-0.168736 * r - 0.331264 * g + 0.5 * b) * 224 / 255) < 1.6 && fabs(v - 128 - (0.5 * r - 0.418688 * g - 0.081312 * b) * 224 / 255) < 1.6);
    }
    {  // vibrance: weak colours gain more than strong ones, in proportion; grey stays grey and nothing goes past the end
        const int w = 64, h = 48;
        std::vector<uint8_t> bay(w * h), rgb(w * h * 3);
        Plain s;
        s.denoise = s.shading = 0;
        ps3eye::Processor p;
        p.configure(w, h);
        auto spread = [&](int r, int g, int b, int vibrance) {  // red less blue in the middle of a plain picture
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) bay[y * w + x] = (uint8_t)(y & 1 ? (x & 1 ? g : b) : (x & 1 ? r : g));
            s.vibrance = vibrance, p.set(s), p.process(bay.data(), Format::RGB24, rgb.data(), false);
            double d = 0;
            for (int i = 0; i < w * h; i++) d += rgb[i * 3 + 2] - rgb[i * 3];
            return d / (w * h);
        };
        const double weak = spread(115, 110, 105, 100) / spread(115, 110, 105, 0), strong = spread(180, 110, 60, 100) / spread(180, 110, 60, 0);
        const double most = spread(254, 100, 0, 100) / spread(254, 100, 0, 0), less = spread(115, 110, 105, -100) / spread(115, 110, 105, 0);
        printf("vibrance 100: a weak colour %.2fx, a strong one %.2fx, a full one %.2fx; -100: the weak one %.2fx\n", weak, strong, most, less);
        CHECK(fabs(weak - 1.96) < 0.05 && fabs(strong - 1.53) < 0.05 && most < 1.03 && less < 0.1 && fabs(spread(110, 110, 110, 100)) < 0.1);
    }
    {  // the sensor's gamma undone and put back leaves every value as it was; full white stays white
        for (int i = 0; i < 256; i++) CHECK(ps3eye::Camera::encoded(ps3eye::Camera::linear((uint8_t)i)) == i);
        CHECK(ps3eye::Camera::encoded(ps3eye::Camera::linear(255) - 16384) == 255);
    }
    {  // the digital lift: nothing at 1; else in order, black and white stay, dark parts get that many times the light;
        // and a dark noisy picture comes out as bright with the noise filter as without
        uint8_t lut[4096];
        ps3eye::Processor::blackIn = ps3eye::kBlackIn;  // frames as Camera gives them: twice the light above black is twice the light
        for (double lift : {1.0, 4.0}) {
            ps3eye::Processor::liftCurve(lift, lut);
            const auto out = [&](double light) { return (ps3eye::Camera::linear(lut[lround(ps3eye::Camera::encodedAt(ps3eye::kBlackIn / 64.0 + light) * 16)]) - ps3eye::kBlackOut) / 64.0; };
            printf("frames' black at lift %.0f: %.2f, light 5 -> %.1f, 10 -> %.1f, white %d\n", lift, out(0), out(5), out(10), lut[4080]);
            CHECK(fabs(out(0)) < 0.2 && fabs(out(5) / lift / 5 - 1.05) < 0.08 && fabs(out(10) / lift / 10 - 1.05) < 0.08 && lut[4080] == 255);
        }
        ps3eye::Processor::blackIn = ps3eye::kBlackOut;
        ps3eye::Processor::liftCurve(1, lut);
        for (int i = 0; i < 256; i++) CHECK(lut[i << 4] == i);
        for (double lift : {1.5, 7.75}) {
            ps3eye::Processor::liftCurve(lift, lut);
            for (int i = 1; i < 4096; i++) CHECK(lut[i] >= lut[i - 1]);
            const auto light = [](int code) { return (ps3eye::Camera::linear((uint8_t)code) - ps3eye::kBlackOut) / 64.0; };
            const double at = light(lut[22 << 4]) / light(22);
            printf("lift %.2f: %.2f times the light at code 22, code 8 -> %d, 220 -> %d\n", lift, at, lut[8 << 4], lut[220 << 4]);
            CHECK(abs(lut[8 << 4] - 8) <= 1 && lut[255 << 4] == 255 && lut[220 << 4] < 255 && fabs(at / lift - 1) < 0.12);
        }
        const int w = 64, h = 48;
        std::vector<uint8_t> bay(w * h), out(w * h * 3);
        double mean[2] = {};
        for (int dn = 0; dn < 2; dn++) {
            Plain s;
            s.denoise = dn, s.shading = 0;
            ps3eye::Processor p;
            p.configure(w, h), p.set(s), p.setLift(4);
            uint32_t rnd = 7;
            for (int f = 0; f < 40; f++) {
                for (auto &v : bay) rnd ^= rnd << 13, rnd ^= rnd >> 17, rnd ^= rnd << 5, v = (uint8_t)(20 + (rnd >> 8) % 7 + (rnd >> 16) % 7);  // 26, triangular
                p.process(bay.data(), Format::RGB24, out.data(), false);
            }
            for (uint8_t v : out) mean[dn] += (double)v / out.size();
        }
        printf("lifted 4 times, code 26 -> %d; mean without the noise filter %.1f, with it %.1f\n", (ps3eye::Processor::liftCurve(4, lut), lut[26 << 4]), mean[0], mean[1]);
        CHECK(fabs(mean[0] - lut[26 << 4]) < 2 && fabs(mean[1] - lut[26 << 4]) < 2);
    }
    {  // bias frames with the lens open: the pattern is found, the scene is not taken for it
        ps3eye::DarkMaps m;
        m.w = 320, m.h = 240;
        const int n = 320 * 240;
        std::vector<float> f[3] = {std::vector<float>(n), std::vector<float>(n), std::vector<float>(n)}, truth(n);
        uint32_t r = 1;
        auto noise = [&] { double v = 0; for (int k = 0; k < 6; k++) r = r * 1664525 + 1013904223, v += (r >> 8) / 16777216.0 - 0.5; return v * 1.414; };  // sd 1
        std::vector<double> col(320), row(240);
        for (double &v : col) v = 80 * noise();
        for (double &v : row) v = 40 * noise();
        double all = 0, left = 0, leftRows = 0;
        for (int i = 0; i < n; i++) {
            const int x = i % 320, y = i / 320;
            truth[i] = (float)(col[x] + row[y] + 190 * noise()), all += truth[i] * truth[i] / n;
            const double light = x > 200 && y < 120 ? 600 : x + y;  // per row of exposure: a window with a hard edge, a slope elsewhere
            for (int k = 0; k < 3; k++) f[k][i] = (float)(1100 + truth[i] + light * (k < 2 ? 1 : 5) + (k < 2 ? 68 : 96) * noise());
        }
        CHECK(ps3eye::biasMap(f[0], f[1], f[2], true, m));
        for (int i = 0; i < n; i++) left += (truth[i] - m.fixed[i]) * (truth[i] - m.fixed[i]) / n;
        CHECK(ps3eye::biasMap(f[0], f[1], f[2], false, m) && abs(m.fixed[0] - m.fixed[1] - m.fixed[3200] + m.fixed[3201]) < 3);
        for (int i = 0; i < n; i++) leftRows += (truth[i] - m.fixed[i]) * (truth[i] - m.fixed[i]) / n;
        printf("bias frames: pattern %.2f codes, left %.2f, with rows and columns only %.2f\n", sqrt(all) / 64, sqrt(left) / 64, sqrt(leftRows) / 64);
        CHECK(left < all / 8 && leftRows < all && leftRows > left);
        std::fill(f[2].begin(), f[2].end(), 16383.0f);
        CHECK(!ps3eye::biasMap(f[0], f[1], f[2], true, m));
    }
    {  // a camera without dark frames: the row pattern they all have, only in the modes where it is known
        ps3eye::DarkMaps m;
        m.w = 640, m.h = 480, m.fps = 60, m.fixed.assign(640 * 480, 0);
        double sum = 0, square = 0;
        CHECK(ps3eye::usualRows(m) && m.fixed[640] == m.fixed[640 + 639] && m.fixed[0] != m.fixed[640 * 3]);
        for (int16_t v : m.fixed) sum += v / 64.0, square += v / 64.0 * v / 64.0;
        CHECK(fabs(sum / m.fixed.size()) < 0.02 && sqrt(square / m.fixed.size()) > 0.6 && sqrt(square / m.fixed.size()) < 1);
        m.fps = 50;
        CHECK(!ps3eye::usualRows(m));
    }
    {  // the fast rates
        using ps3eye::Camera;
        CHECK(Camera::rateFor(640, 120) == 120 && Camera::rateFor(640, 110) == 100 && Camera::rateFor(320, 375) == 375 && Camera::rateFor(320, 260) == 250);
        for (int w : {640, 320}) for (int f : Camera::rates(w)) CHECK(fabs(Camera::exactRate(w, f) - f) < 1);  // what a mode is called is what it does
    }
    {  // dark offsets in integer arithmetic match the double-precision formula within 1/16 of a code
        ps3eye::DarkMaps m;
        m.w = 64, m.h = 48, m.lines = 51;
        const int n = m.w * m.h;
        std::vector<float> fixed(n), sliding(m.lines * m.w);
        std::vector<int16_t> off(n);
        uint32_t rnd = 7;
        auto random = [&] { return rnd ^= rnd << 13, rnd ^= rnd >> 17, rnd ^= rnd << 5, (float)((int)(rnd >> 20) - 2048); };  // up to 32 codes either way
        for (float &v : fixed) v = random();
        for (float &v : sliding) v = random();
        // Taken apart again from three exposures: what is subtracted must be right, how it is shared doesn't matter.
        auto at = [&](int x, int y, int lines) { return fixed[y * m.w + x] + sliding[(y + lines) % m.lines * m.w + x]; };
        const std::vector<int> exposures = {50, 39, 24, 9};
        std::vector<std::vector<float>> maps;
        for (int e : exposures) {
            maps.emplace_back(n);
            for (int i = 0; i < n; i++) maps.back()[i] = at(i % m.w, i / m.w, e);
        }
        const int L = m.lines;
        ps3eye::splitDark(maps, exposures, L, m);
        const int16_t black[2][4] = {{1144, 1155, 1150, 1145}, {1109, 1128, 1112, 1118}};
        memcpy(m.black, black, sizeof black);
        double worst = 0;
        for (uint64_t key : {0ull | 128 << 8 | 128 << 16 | 128ull << 24 | 50ull << 32, 48ull | 64 << 8 | 128 << 16 | 255ull << 24 | 31ull << 32, 79ull | 200 << 8 | 100 << 16 | 30ull << 24 | 18ull << 32, 17ull | 128 << 8 | 128 << 16 | 128ull << 24 | 50ull << 32, 79ull | 1 << 7 | 73 << 8 | 111 << 16 | 255ull << 24 | 32ull << 32, 0ull | 1 << 7 | 73 << 8 | 111 << 16 | 147ull << 24 | 18ull << 32}) {
            ps3eye::darkOffsetsFor(m, key, off.data());
            const int g = key & 127;
            const double sc[4] = {ps3eye::darkWbScale(key >> 16 & 255), ps3eye::darkWbScale(key >> 8 & 255), ps3eye::darkWbScale(key >> 24 & 255), ps3eye::darkWbScale(key >> 16 & 255)};
            const double up = ((1 << (g >> 4)) * (1 + (g & 15) / 16.0) - 1) / 30;
            for (int y = 0; y < m.h; y++)
                for (int x = 0; x < m.w; x++) {
                    const int c = (y & 1) * 2 + (x & 1);
                    const double want = (black[0][c] + (black[1][c] - black[0][c]) * up + at(x, y, (int)(key >> 32)) * ps3eye::darkShareOf(g, c == 2 && (key >> 7 & 1))) * sc[c] - ps3eye::kBlackIn;
                    worst = (std::max)(worst, fabs(want - off[y * m.w + x]));
                }
        }
        printf("dark offsets: worst error %.1f/64 code\n", worst);
        CHECK(worst <= 4);
    }
    {  // what every pixel shows of its own in dim light: found from pictures at a few exposures, and gone at any other light, gain and colour gain
        using namespace ps3eye;
        const int n = 640 * 480;
        uint32_t rnd = 3;
        auto random = [&] { return rnd ^= rnd << 13, rnd ^= rnd >> 17, rnd ^= rnd << 5, (rnd >> 8) / 8388608.0 - 1; };
        std::vector<float> a(n), b(n);  // some of it comes with the first light, some only later
        for (int i = 0; i < n; i++) a[i] = (float)random(), b[i] = (float)random();
        auto own = [&](int i, double light) { return 0.5 * a[i] * light / (light + 0.5) + 0.8 * b[i] * light / (light + 6); };
        std::vector<std::vector<float>> means;
        for (double light : {0.62, 1.2, 2.5, 4.9, 9.4, 18.8, 30.0}) {
            means.emplace_back(n);
            for (int i = 0; i < n; i++) means.back()[i] = (float)(16 + light * (1 + 0.1 * (i % 640) / 640) + own(i, light) + 0.3 * sin(i / 640 * 0.7) + 0.02 * random());  // uneven, with the screen's flicker
        }
        std::vector<int8_t> map, by;
        const double alike = pixelMap(means, map);
        std::vector<int16_t> off(n, 0);
        double most = 0, dim = 0;
        for (int w : {640, 320}) {
            spreadPixels(map, w, by);
            const int h = w * 3 / 4;
            for (int step : {0, 32, 48}) {
                const double times = gainOf(step) / gainOf(kPixelStep);
                const uint64_t key = (uint64_t)step | 128 << 8 | 128 << 16 | 128ull << 24;
                static EvenPixels e;
                evenPixelsFor(key, e);
                for (double light : {0.9, 3.5, 7.0, 25.0}) {
                    std::vector<uint8_t> in(w * h), out(w * h);
                    std::vector<double> is(w * h);
                    for (int y = 0; y < h; y++)
                        for (int x = 0; x < w; x++) {
                            double v = own(y * 640 + x, light);
                            if (w == 320) {
                                const int r = y / 2 * 4 + (y & 1), c = x / 2 * 4 + (x & 1) * 3 - 8, d = c + 2;
                                v = c < 0 ? 0 : (own(r * 640 + c, light) + own(r * 640 + d, light) + own((r + 2) * 640 + c, light) + own((r + 2) * 640 + d, light)) / 4;
                            }
                            is[y * w + x] = v * times;
                        }
                    double was = 0, left = 0, sum = 0;
                    std::vector<double> shown(w * h, 0.0), then(w * h, 0.0);
                    for (int k = 0; k < 16; k++) {  // the steps between two codes are coarser than what is looked for, so with some noise
                        for (int i = 0; i < w * h; i++) in[i] = Camera::encoded((int)lround(kBlackIn + ((light * times + is[i]) + 2 * random()) * 64));
                        for (int from = 0; from < w * h; from += 4000) evenPixels(&in[from], from, (std::min)(4000, w * h - from), w, off.data(), by.data(), e, &out[from]);
                        for (int i = 0; i < w * h; i++) shown[i] += Camera::linear(out[i]) / 1024.0, then[i] += Camera::linear(in[i]) / 1024.0;
                    }
                    double mean = 0, meanWas = 0;
                    for (int i = 0; i < w * h; i++) mean += shown[i] / (w * h), meanWas += then[i] / (w * h);
                    for (int i = 0; i < w * h; i++) was += (then[i] - meanWas) * is[i], left += (shown[i] - mean) * is[i], sum += is[i] * is[i];  // how much of it is in there
                    // Each pixel's own noisy value says how bright it is there, so near black a part stays; what is well under a code (gain 1, partly 320 x 240) can't be written.
                    if (step && light > 3) most = (std::max)(most, fabs(left / sum) * w / 640);
                    if (step && light < 3) dim = (std::max)(dim, fabs(left / sum) * w / 640);
                    CHECK(fabs(was / sum - 1) < 0.15);
                }
            }
        }
        printf("pixels evened out: at most %.0f %% of it is left (twice that at 320 x 240), near black %.0f %% (the same); neighbours alike %.3f\n", most * 100, dim * 100, alike);
        CHECK(most < 0.2 && dim < 0.4 && fabs(alike) < 0.05);
        // Nothing known: the same picture to the byte as without.
        static EvenPixels e;
        evenPixelsFor(32ull | 128 << 8 | 128 << 16 | 128ull << 24, e);
        spreadPixels(std::vector<int8_t>((size_t)kPixelLevels * n), 640, by);
        std::vector<uint8_t> in(n), out(n);
        for (int i = 0; i < n; i++) in[i] = (uint8_t)(i * 2654435761u >> 24), off[i] = (int16_t)(random() * 200);
        evenPixels(in.data(), 0, n, 640, off.data(), by.data(), e, out.data());
        for (int i = 0; i < n; i++) CHECK(out[i] == Camera::encoded(Camera::linear(in[i]) - off[i]));
        // A room instead of a white screen is seen.
        for (auto &m : means) for (int i = 0; i < n; i++) m[i] += (float)((i % 640 / 3 + i / 640 / 3) % 2 * 1.5);
        CHECK(pixelMap(means, map) > 0.15);
    }
    {  // white stays white beside black, with either demosaic and with shading, which goes over it
        int bad = 0;
        for (int w : {320, 640}) for (int k = 0; k < 8; k++) for (int period : {2, 4, 6, 8, 16}) for (int way = 0; way < 3; way++) {
            const int h = w * 3 / 4;
            ps3eye::Settings s;
            s.demosaic = k & 1, s.sharpen = k & 2, s.shading = k >> 2, s.antiFlicker = 0;
            ps3eye::Processor p;
            uint16_t shade[ps3eye::kShadeN];
            std::fill_n(shade, ps3eye::kShadeN, (uint16_t)6000);
            p.configure(w, h), p.set(s), p.setShading(shade);
            std::vector<uint8_t> in(w * h), out(w * h * 2);
            for (int i = 0; i < w * h; i++) in[i] = ((way != 1 ? i % w / period : 0) + (way ? i / w / period : 0)) & 1 ? 255 : 0;
            p.begin(ps3eye::Format::YUY2, out.data(), false, 1), p.rows(in.data(), h);
            for (int y = 8; y < h - 8; y++) for (int x = 8; x < w - 8; x++) {
                bool white = true;
                for (int d = 0; d < 9; d++) white &= in[(y + d / 3 - 1) * w + x + d % 3 - 1] == 255;
                bad += white && out[((size_t)y * w + x) * 2] < 200;
            }
        }
        printf("white beside black: %d pixels turned dark\n", bad);
        CHECK(!bad);
    }
    {  // Processor::patches: strong grain in a first frame, where there is no average yet, goes down on both sides of an edge, and the edge stays
        using namespace ps3eye;
        const int W = 640, H = 480;
        std::vector<uint8_t> in(W * H), out[2] = {std::vector<uint8_t>(W * H * 3), std::vector<uint8_t>(W * H * 3)};
        std::mt19937 r(5);
        std::normal_distribution<double> grain(0, 5);
        for (int i = 0; i < W * H; i++) in[i] = (uint8_t)lround((i % W < W / 2 ? 90 : 170) + grain(r));
        double err[2] = {}, side[2][2] = {};
        for (int on = 0; on < 2; on++) {
            Plain s;
            s.denoise = on, s.demosaic = 0, s.shading = 0, s.adjust = 0;
            Processor p;
            p.configure(W, H), p.set(s), p.process(in.data(), Format::RGB24, out[on].data(), false);
            auto at = [&](int x, int y) { return (double)out[on][(y * W + x) * 3 + 1]; };
            for (int y = 8; y < H - 8; y++)
                for (int x = W / 2 - 1 - (y & 1); x < W / 2 + 2; x += 2) side[on][x >= W / 2] += at(x, y);
            for (int half = 0; half < 2; half++) {
                double a = 0, b = 0, n = 0;
                for (int y = 8; y < H - 8; y++) for (int x = half * W / 2 + 8 + (y & 1); x < (half + 1) * W / 2 - 8; x += 2) a += at(x, y), b += at(x, y) * at(x, y), n++;
                err[on] += b / n - a / n * a / n;
            }
        }
        const double edge = (side[1][1] - side[1][0]) / (side[0][1] - side[0][0]);
        double mesh = 0;  // how far the two kinds of green are apart, over 5 x 5 cells: seen as a fine mesh
        int meshes = 0;
        for (int y = 16; y < H - 16; y += 10) for (int x = 16; x < W - 16; x += 10) {
            if (x > W / 2 - 16 && x < W / 2 + 8) continue;
            double d = 0;
            for (int v = 0; v < 10; v += 2) for (int u = 0; u < 10; u += 2) d += (out[1][((y + v) * W + x + u) * 3 + 1] - out[1][((y + v + 1) * W + x + u + 1) * 3 + 1]) / 25.0;
            mesh += d * d, meshes++;
        }
        mesh = sqrt(mesh / meshes);
        printf("strong grain without an average: %.2f of it left, an edge keeps %.3f of its height, the greens %.2f codes apart\n", sqrt(err[1] / err[0]), edge, mesh);
        CHECK(err[1] < err[0] * 0.25 && fabs(edge - 1) < 0.02 && mesh < 0.6);
    }
    {  // Processor::setSqueezed: noise that neighbours share is not motion, in a compressed picture
        using namespace ps3eye;
        const int W = 320, H = 240;
        double change[2] = {};
        for (int on = 0; on < 2; on++) {
            Plain s;
            s.denoise = 1, s.demosaic = 0, s.shading = 0, s.adjust = 0;
            Processor p;
            p.configure(W, H), p.set(s), p.setSqueezed(on != 0);
            std::mt19937 r(6);
            std::normal_distribution<double> g;
            std::vector<uint8_t> in(W * H), out(W * H * 3), last;
            std::vector<double> shared(W * H / 36 + W);
            for (int f = 0; f < 60; f++) {
                for (double &v : shared) v = 1.5 * g(r);
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) in[y * W + x] = (uint8_t)lround(110 + 3 * g(r) + shared[y / 6 * (W / 6) + x / 6]);
                p.process(in.data(), Format::RGB24, out.data(), false);
                if (f >= 50) for (int i = 1; i < W * H * 3; i += 3) change[on] += pow(out[i] - last[i], 2) / (W * H * 10);
                last = out;
            }
        }
        printf("noise that neighbours share: still parts change by %.2f codes, %.2f when it is known\n", sqrt(change[0]), sqrt(change[1]));
        CHECK(change[1] < change[0] * 0.5);
    }
    for (double drift : {0.0, 0.003}) {  // light bands: a 25 % 100 Hz light (plus 8 % 2nd harmonic) at 640x480 60 fps is removed
        // to under 2 %; also with the mains 0.18 % too fast (lamps follow it exactly: recordings of 20 December, looked at again on the 24th)
        const int W = 640, H = 480, F = 510;
        const double P = 306;
        std::vector<uint8_t> scene(W * H), bay(W * H), outA(W * H * 3), outB(W * H * 3);
        uint32_t rnd = 1;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                rnd = rnd * 1664525 + 1013904223;
                scene[y * W + x] = (uint8_t)(60 + 60 * sin(x / 37.0) * cos(y / 53.0) + (rnd >> 28) + (y * 40 / H));
            }
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.gamma = 100, s.contrast = 100, s.brightness = 0, s.saturation = 100, s.hue = 0;
        ps3eye::Processor pa, pb;
        pa.configure(W, H), pb.configure(W, H);
        pa.set(s), pb.set(s);
        pa.setLight(P, F);
        double before = 0, after = 0;
        for (int n = 0; n < 180; n++) {
            for (int y = 0; y < H; y++) {
                const double t = 2 * 3.14159265358979 * (((double)n * F + y) / P + n * drift);
                const double g = 1 + 0.25 * cos(t + 1) + 0.08 * cos(2 * t + 2);
                for (int x = 0; x < W; x++) {
                    rnd = rnd * 1664525 + 1013904223;
                    int v = (int)lround(ps3eye::Camera::encoded((int)lround(ps3eye::kBlackOut + (ps3eye::Camera::linear(scene[y * W + x]) - ps3eye::kBlackOut) * g)) + ((int)(rnd >> 29) - 4) * 0.5);
                    bay[y * W + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
                }
            }
            pa.process(bay.data(), Format::RGB24, outA.data(), false);
            pb.process(scene.data(), Format::RGB24, outB.data(), false);  // the same picture without the light's bands
            if (n == 0 || n == 179) {  // first-harmonic amplitude of the green row means against the band-free picture
                double c = 0, sn = 0;
                for (int y = 8; y < H - 8; y++) {
                    double a = 0, b = 0;
                    for (int x = 0; x < W; x++) a += ps3eye::Camera::linear(outA[(y * W + x) * 3 + 1]) - ps3eye::kBlackOut, b += ps3eye::Camera::linear(outB[(y * W + x) * 3 + 1]) - ps3eye::kBlackOut;
                    const double t = 2 * 3.14159265358979 * y / P;
                    c += (a / b - 1) * cos(t), sn += (a / b - 1) * sin(t);
                }
                (n ? after : before) = 2 * hypot(c, sn) / (H - 16);
            }
        }
        printf("light bands%s: %.1f %% -> %.2f %% after 180 frames (light measured at %.1f %%, turn %.4f a frame)\n", drift ? " (mains off)" : "", before * 100, after * 100, pa.lamps().amplitude() * 100, pa.lamps().rate() * 2 - 1);
        CHECK(before > 0.2 && after < 0.02);
        CHECK(pa.lamps().amplitude() > 0.2 && pa.lamps().amplitude() < 0.3);  // it measured the light's 25 %
    }
    // A hand waved under a tube and an LED that are out of step, and the exposure following it, as automatic does: less flicker is left
    // than without the removal at every moment (0.2 s means), and right afterwards it is as good as before (until 24 December the
    // removal lost its hold here, and at 75 fps ran away).
    for (int fps : {60, 75, 90, 120}) {
        enum { X = ps3eye::LampLight::X, S = ps3eye::LampLight::S };
        const double tau = 2 * 3.14159265358979, lines0 = fps == 90 ? 459 : 508;
        ps3eye::LampLight l;
        l.start(50.0 / fps, 50.0 / fps / 510, 480);
        std::vector<double> light(S * X), last(S * X), left, plain;
        uint32_t r = 5;
        double lines = lines0;
        int since = 9;
        auto pulse = [&](double part, double hz, double phase, double t0, double t1) { return part * (sin(tau * hz * t1 + phase) - sin(tau * hz * t0 + phase)) / (tau * hz * (t1 - t0)); };
        for (int n = 0; n < fps * 9; n++) {
            const double t = n / (double)fps - 4;
            const bool wave = t >= 0 && t < 3;
            const double want = wave ? lines0 * (0.8 + 0.2 * cos(tau * 0.8 * t)) : lines0;
            since++;
            if (fabs(want - lines) > 0.04 * lines0 || (!wave && want != lines)) lines = want, since = 0;
            l.next(lines, since > 1, 1, true);
            double e = 0, u = 0;
            for (int j = 0; j < S; j++) {
                double part[X];
                l.row(j * 8 + 4, part);
                const double t1 = (n + 1 + (j * 8 + 4) / 510.0) / fps, t0 = t1 - lines / 510 / fps;
                const double tube = 1 + pulse(0.08, 50.03, 1, t0, t1) + pulse(0.28, 100.06, 0.3, t0, t1) + pulse(0.08, 200.12, 1.1, t0, t1);
                const double led = 1 + pulse(0.40, 100.06, 2.57, t0, t1) + pulse(0.17, 200.12, 2, t0, t1);
                for (int i = 0; i < X; i++) {
                    const double share = i < 5 ? 0.9 : i > 10 ? 0.1 : 0.9 - 0.13 * (i - 4), lamp = share * tube + (1 - share) * led;
                    double scene = 6 + 3 * sin(i * 0.65) * cos(j * 0.1);
                    if (wave && j > 10 && fabs(i - 8 - 6.5 * sin(tau * 2.5 * t)) < 5 && (i + (int)(100 + 6.5 * sin(tau * 2.5 * t))) % 3) scene = 7;
                    r ^= r << 13, r ^= r >> 17, r ^= r << 5;
                    light[j * X + i] = scene * lines / lines0 * lamp * (1 + ((r >> 16) / 65536.0 - 0.5) * 0.08);
                    const double now = lamp / (1 + part[i]), d = now - last[j * X + i];
                    if (n) e += d * d / 2 / (S * X);
                    last[j * X + i] = now, u += (lamp - 1) * (lamp - 1) / (S * X);
                }
            }
            l.frame(light.data());
            left.push_back(sqrt(e)), plain.push_back(sqrt(u));
        }
        auto mean = [&](const std::vector<double> &v, double from, double to) { double m = 0; int c = 0; for (int n = (int)(from * fps); n < (int)(to * fps); n++) m += v[n], c++; return 100 * m / c; };
        double worst = 0;
        for (double t = 2; t < 8.8; t += 0.1) worst = (std::max)(worst, mean(left, t, t + 0.2) / mean(plain, t, t + 0.2));
        printf("lamps out of step, %d fps: %.2f %% flicker; before a hand waves %.2f, meanwhile %.2f, 0.2 s after %.2f; never over %.0f %% of the untreated\n", fps, mean(plain, 2, 4), mean(left, 2, 4), mean(left, 4, 7),
               mean(left, 7.2, 7.7), 100 * worst);
        CHECK(mean(left, 2, 4) < 0.35 * mean(plain, 2, 4) && mean(left, 7.2, 7.7) < 1.5 * mean(left, 2, 4) + 0.1 && worst < 0.8);
    }
    ps3eye::Processor::blackIn = ps3eye::kBlackIn;  // two exposures come from a camera only, and kWhite is above this black
    for (const bool jumps : {false, true}) {  // Two exposures in turn: both kinds of frame give the same picture, up to 3.5 times white has detail,
        // what moves leaves no trail, and little light is no noisier than with the long exposure alone. The second time as the sensor does it
        // at 120 fps: over code 180 comes 255.
        using ps3eye::Camera;
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3), outA(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.antiFlicker = ps3eye::kFlickerOff;
        ps3eye::Processor both, steps, alone;
        for (auto *p : {&both, &steps, &alone}) p->configure(W, H), p->set(s), p->setLift(1);
        uint32_t rnd = 1;
        auto noise = [&] { double v = 0; for (int k = 0; k < 6; k++) rnd = rnd * 1664525 + 1013904223, v += (rnd >> 8) / 16777216.0 - 0.5; return v * 1.414; };
        // Columns 0-479: light from dark to 3.5 times white, a hand 60 wide of 0.5 on the lower half moving 6 a frame; the rest: 0.04 of white.
        auto lightAt = [](int x, int y, int n) { return x >= 480 ? 0.04 : y > 260 && abs(x - (n * 6 % 360 + 60)) < 30 ? 0.5 : 0.02 + 3.48 * x / 480 * x / 480; };
        auto shoot = [&](double much, int n) {  // the short one's black half a code higher in red
            const double off = much < 1 ? 0.5 : 0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    const double l = lightAt(x, y, n) * much * 240 + (much < 1 ? ps3eye::Processor::leftOver(lightAt(x, y, n) * 240 / 256) / 64 : 0);
                    const uint8_t code = Camera::encoded((int)(ps3eye::Processor::blackIn + 64 * (std::min)(l + (y & 1 ? 0 : x & 1 ? off : 0) + noise() * sqrt(1 + 0.03 * l), 1000.0)));
                    bay[y * W + x] = jumps && code > 180 ? 255 : code;
                }
        };
        double level[2][12] = {}, red[2] = {}, dark[2] = {}, darkAlone = 0, trail = 0;
        for (int n = 0; n < 100; n++) {
            const bool brief = n & 1;
            shoot(brief ? 0.25 : 1, n);
            both.setExposure(brief ? 127 : 508, brief ? Camera::kShort : Camera::kLong, brief ? 0.25f : 1.0f);
            both.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), both.rows(bay.data(), H);
            steps.setExposure(brief ? 127 : 508, brief ? Camera::kShort : Camera::kLong, brief ? 0.25f : 1.0f);
            steps.begin(ps3eye::Format::RGB24, outA.data(), false, n + 1);
            for (int r = 1; r <= H; r += r < H - 7 ? 7 : 1) steps.rows(bay.data(), r);
            CHECK(out == outA);
            if (n < 60) continue;  // by then the tone curve has found the brightest part
            auto at = [&](const std::vector<uint8_t> &o, int x0, int x1, int y0, int y1, double *sd) {
                double m = 0, q = 0, c = 0;
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) { const double v = o[(y * W + x) * 3 + 1]; m += v, q += v * v, c++; }
                if (sd) *sd += sqrt((std::max)(q / c - m / c * m / c, 0.0));
                return m / c;
            };
            for (int i = 0; i < 12; i++) level[brief][i] += at(out, i * 40 + 10, i * 40 + 30, 20, 240, nullptr) / 20;
            at(out, 500, 630, 20, 460, &dark[brief]);
            for (int y = 20; y < 460; y++) for (int x = 500; x < 630; x++) red[brief] += out[(y * W + x) * 3 + 2] / 440.0 / 130 / 20;
            const int was = n * 6 % 360 + 60 - 6 * 6;  // where the hand was 6 frames ago, and is no more
            trail += (at(out, was - 20, was + 4, 280, 460, nullptr) - at(out, was - 20, was + 4, 60, 240, nullptr)) / 40;
            if (!brief) alone.begin(ps3eye::Format::RGB24, out.data(), false), alone.rows(bay.data(), H), at(out, 500, 630, 20, 460, &darkAlone);
        }
        double apart = 0;
        for (int i = 0; i < 12; i++) apart = (std::max)(apart, fabs(level[0][i] - level[1][i]));
        printf("two exposures%s: long and short frames differ by %.2f codes; white %.0f, twice %.0f, 3.2 times %.0f; trail %+.2f; noise in the dark %.2f and %.2f, the long one alone %.2f; dark red %.2f and %.2f\n",
               jumps ? ", white already at code 180" : "", apart, level[0][6], level[0][8], level[0][11], trail, dark[0] / 20, dark[1] / 20, darkAlone / 20, red[0], red[1]);
        CHECK(apart < 1 && level[0][8] > level[0][6] + 5 && (jumps || level[0][11] > level[0][8] + 8) && level[0][11] <= 255 && fabs(trail) < 1.2);  // with jumps the darker one is full there too
        CHECK(fabs(red[0] - red[1]) < 0.3);
        CHECK(dark[0] < darkAlone * 1.1 && dark[1] < darkAlone * 1.3);
    }
    {  // Small lamps on a light wall, beside a sunlit window as bright as is ever counted: they stay white. The local curve makes such a
        // lamp brighter still, which once read past the tone curve's end.
        using ps3eye::Camera;
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.antiFlicker = ps3eye::kFlickerOff;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s), p.setLift(1);
        int least = 255;
        for (int n = 0; n < 160; n++) {
            const bool brief = n & 1;
            const double much = brief ? 1 / 9.0 : 1;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const double l = (x < 200 ? 8 : x % 64 < 2 && y % 64 < 2 ? 8 : 0.25) * much * 240;
                bay[y * W + x] = Camera::encoded((int)(ps3eye::Processor::blackIn + 64 * (std::min)(l, 1000.0)));
            }
            p.setExposure(brief ? 56 : 508, brief ? Camera::kShort : Camera::kLong, (float)much);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
            if (n > 140) for (int y = 64; y < H; y += 64) for (int x = 256; x < W; x += 64) least = (std::min)(least, (int)out[(y * W + x) * 3 + 1]);
        }
        printf("small lamps on a light wall beside a sunlit window: %d or brighter\n", least);
        CHECK(least > 245);
    }
    for (const int fps : {60, 120}) {  // A room at 0.15 of white under a window of 3 times white, bluish, with stripes of 10 %: the room stays as it is with one
        // exposure, the stripes show and the blue stays blue. At 120 fps with one bright pixel in fifty full by mistake.
        using ps3eye::Camera;
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.hdr = 1, s.antiFlicker = ps3eye::kFlickerOff;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s), p.setLift(1), p.setLight(0, 510, fps);
        uint32_t rnd = 1;
        auto part = [&](int x0, int x1, int y0, int y1, int c) { double m = 0; for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) m += out[(y * W + x) * 3 + c]; return m / (x1 - x0) / (y1 - y0); };
        for (int n = 0; n < 120; n++) {
            const bool brief = n & 1;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const double much = (y < 160 ? 3 * (x / 32 & 1 ? 1.05 : 0.95) * (y & 1 && !(x & 1) ? 1.2 : !(y & 1) && x & 1 ? 0.8 : 1) : 0.15) * 240;
                uint8_t &b = bay[y * W + x] = Camera::encoded((int)(ps3eye::Processor::blackIn + 64 * (std::min)(much * (brief ? 0.125 : 1) + (brief ? ps3eye::Processor::leftOver(much / 256) / 64 : 0), 1000.0)));
                rnd = rnd * 1664525 + 1013904223;
                if (fps == 120 && b > 135 && (rnd >> 8) % 50 == 0) b = 255;
            }
            p.setExposure(brief ? 64 : 508, brief ? Camera::kShort : Camera::kLong, brief ? 0.125f : 1.0f);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
        }
        const double bright = part(292, 316, 60, 100, 1), dark = part(324, 348, 60, 100, 1), blue = part(292, 348, 60, 100, 0) - part(292, 348, 60, 100, 2), room = part(300, 340, 300, 400, 1);
        int specks = 0;
        for (int y = 8; y < 150; y++) for (int x = 0; x < W; x++) specks += x % 32 > 6 && x % 32 < 26 && fabs(out[(y * W + x) * 3 + 1] - (x / 32 & 1 ? bright : dark)) > 20;
        printf("a room under a window, %d fps: room at %.1f, stripes %.1f and %.1f, blue %.1f over red, %d specks\n", fps, room, dark, bright, blue, specks);
        CHECK(bright - dark > 5 && blue > 20 && bright < 245 && fabs(room - 105) < 1.5 && specks < 60);
    }
    for (int kind = 0; kind < 5; kind++) {  // Colours blown out in both frames. White paper under a warm lamp up to 12 times white: the darker frame, 8 times
        // darker, loses green, then red, then blue; the picture stays grey and never gets darker towards the lamp. A red light stays red.
        // Kind 3: at 120 fps a pixel goes full somewhere between a third and two thirds of that. Kind 4: black as far off as at 100 fps (30 December).
        static const char *const names[] = {"warm lamp", "red light", "warm lamp, full pixels", "warm lamp, 120 fps", "warm lamp, black too high"};
        using ps3eye::Camera;
        const int W = 640, H = 96;  // the lower half is dark, to learn black from
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.hdr = 1, s.antiFlicker = ps3eye::kFlickerOff;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s), p.setLift(1);
        if (kind == 3) p.setLight(0, 510, 120);
        const double times[3] = {1, 0.8, 2.2};  // of green, red, blue in the darker frame
        for (int n = 0; n < 160; n++) {
            const double much = n & 1 ? 0.125 : 1;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const int c = (x ^ y) & 1 ? y & 1 ? 2 : 1 : 0;
                double light[3];
                for (int i = 0; i < 3; i++) light[i] = (y < H / 2 ? 12.0 * x * x / W / W : 0.02 * x / W) * (kind == 1 && i != 1 ? 0.2 : 1) * 240 * much / (n & 1 ? times[i] : 1);
                if (kind == 2 && n & 1) for (int i = 0; i < 3; i++) for (int o = 0; o < 3; o++) if (o != i) light[i] += 0.062 * (std::max)(light[o] - 240, 0.0);  // full pixels spill
                if (kind == 3 && n & 1 && light[c] > 80 + (x * 7919 + y * 104729) % 80) light[c] = 240;
                if (kind == 4 && n & 1) light[c] += c == 2 ? 4.3 : 2.5;
                bay[y * W + x] = Camera::encoded((int)(ps3eye::Processor::blackIn + (std::min)(64 * light[c], 15360.0)));
                if (kind == 3 && n & 1 && light[c] == 240) bay[y * W + x] = 255;
            }
            p.setExposure(508, n & 1 ? Camera::kShort : Camera::kLong, (float)much, n & 1 ? kind == 2 ? 1.0f : 2.0f : 4.0f, n & 1 ? (float)times[1] : 1, n & 1 ? (float)times[2] : 1);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
        }
        double colour = 0, back = 0, was = 0;
        for (int x = 8; x < W - 8; x += 8) {
            double m[3] = {};
            for (int y = 8; y < 40; y++) for (int i = 0; i < 8; i++) for (int c = 0; c < 3; c++) m[c] += out[(y * W + x + i) * 3 + c] / 256.0;
            colour = (std::max)(colour, (std::max)(fabs(m[0] - m[1]), fabs(m[2] - m[1])));
            back = (std::max)(back, was - m[1]), was = m[1];
            if (kind == 1 && x > W / 4) { CHECK(m[2] > m[1] + 20); }
        }
        printf("blown colours, %s: at most %.1f codes off grey, never more than %.2f darker towards the light, which ends at %.0f\n", names[kind], colour, back, was);
        CHECK(back < 1 && (kind == 1 || colour < 6));
    }
    {  // The darker exposure's gain changes, and with it its black, by a code: in little light no picture may flash for that (28 December: 100 codes).
        using ps3eye::Camera;
        const int W = 640, H = 48;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.hdr = 1, s.antiFlicker = ps3eye::kFlickerOff;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s), p.setLift(7.75);
        uint32_t rnd = 1;
        double first = 0, most = 0;
        for (int n = 0; n < 120; n++) {
            const bool brief = n & 1, after = n >= 80;
            const double much = brief ? after ? 0.11 : 0.25 : 1;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                rnd = rnd * 1664525 + 1013904223;
                bay[y * W + x] = Camera::encoded((int)(ps3eye::Processor::blackIn + 64 * (much * 20 * x / W + (brief ? after ? 1 : -0.3 : 0) + ((rnd >> 20) / 4096.0 - 0.5))));
            }
            p.setExposure(brief && !after ? 127 : brief ? 169 : 508, brief ? Camera::kShort : Camera::kLong, (float)much, brief && after ? 1.3f : 4.0f);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
            double mean = 0;
            for (uint8_t v : out) mean += v / (double)out.size();
            if (n == 70) first = mean;
            if (n > 70) most = (std::max)(most, fabs(mean - first));
        }
        printf("the darker exposure's gain changes: the picture at %.0f by at most %.1f codes\n", first, most);
        CHECK(first > 40 && most < 3);
    }
    {   // The exposure moves on by 30 % while two take turns: the first picture is as bright as the later ones, whichever frame it starts with
        using ps3eye::Camera;
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.hdr = 1;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s);
        double seen[80] = {};
        for (int n = 0; n < 80; n++) {
            const bool brief = n & 1;
            const int lines = brief ? 64 : 508;
            const float asked = 508.0f * (n < 41 ? 0.7f : n < 60 ? 0.9f : 0.75f), light = lines / asked;  // up before a short one, down before a long one
            for (int i = 0; i < W * H; i++) bay[i] = Camera::encoded((int)(ps3eye::Processor::blackIn + 0.4 * 15360 * lines / 508));
            p.setLift(508 / asked), p.setExposure(lines, brief ? Camera::kShort : Camera::kLong, light, 1, 1, 1, asked);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
            for (int x = 40; x < 440; x++) seen[n] += out[(240 * W + x) * 3 + 1] / 400.0;
        }
        printf("two exposures while automatic exposure moves: the first picture at %.1f and %.1f, the later ones %.1f and %.1f\n", seen[41], seen[60], seen[50], seen[70]);
        CHECK(seen[50] > 60 && fabs(seen[41] - seen[50]) < 1.5 && fabs(seen[60] - seen[70]) < 1.5);
        // A frame of which only the upper half arrived. The first one is no partner for the next; a later one is, its lower half being the
        // frame before it, also when the exposure moved in between.
        ps3eye::Processor q;
        q.configure(W, H), q.set(s);
        auto feed = [&](uint64_t id, int rows, float asked) {
            const bool brief = !(id & 1);
            const int lines = brief ? 64 : 508;
            for (int i = 0; i < W * H; i++) bay[i] = Camera::encoded((int)(ps3eye::Processor::blackIn + 0.4 * 15360 * lines / 508));
            q.setLift(508 / asked), q.setExposure(lines, brief ? Camera::kShort : Camera::kLong, lines / asked, 1, 1, 1, asked);
            q.begin(ps3eye::Format::RGB24, out.data(), false, id), q.rows(bay.data(), rows);
            double mean[2] = {};
            for (int x = 40; x < 440; x++) mean[0] += out[(100 * W + x) * 3 + 1] / 400.0, mean[1] += out[(400 * W + x) * 3 + 1] / 400.0;
            return mean[1] - mean[0];  // lower less upper half
        };
        feed(1, H / 2, 400), feed(2, H, 400);
        const bool alone = q.half();
        feed(3, H, 400);
        const bool both = !q.half();
        for (int n = 4; n < 41; n++) feed(n, H, 400);
        feed(41, H / 2, 300);
        const double step = feed(42, H, 300);
        printf("two exposures, half a frame lost: at the start %s, then %s; later the halves differ by %.1f\n", alone ? "not shown" : "SHOWN", both ? "shown" : "NOT SHOWN", step);
        CHECK(alone && both && fabs(step) < 1.5);
        // Dark frames: "every mode" is really every one, once; the shorter list has all that programs are offered.
        const auto every = ps3eye::darkModes(), bias = ps3eye::biasModes(L"nobody");
        auto in = [](const auto &l, int w, int f) { return std::count(l.begin(), l.end(), std::pair<int, int>(w, ps3eye::darkRate(w, f))); };
        for (int w : {640, 320}) for (int f : Camera::rates(w)) CHECK(in(every, w, f) == 1);
        for (auto m : bias) CHECK(in(every, m.first, m.second) == 1);
        CHECK(bias.size() == 22);
        printf("dark frames: %.0f s one mode, %.1f minutes all %d\n", ps3eye::darkSeconds({{640, 60}}), ps3eye::darkSeconds(every) / 60, (int)every.size());
        CHECK(Camera::exactRate(640, 40) == 40 && ps3eye::darkRate(640, 40) == 50 && ps3eye::darkRate(320, 40) == 40 && Camera::rateFor(320, 90) == 93 && ps3eye::darkRate(320, 93) == 90 && Camera::rateFor(320, 137) == 140);
        CHECK(Camera::rateFor(640, 150) == 150 && Camera::exactRate(640, 150) == 150 && Camera::rateFor(640, 140) == 135 && Camera::rateFor(640, 125) == 120 && Camera::rateFor(Camera::kNarrow, 60) == 150 && Camera::exactRate(Camera::kNarrow, 150) == 150 && ps3eye::darkRate(640, 150) == 135);
        CHECK(ps3eye::darkMode(Camera::kNarrow, 150) == ps3eye::DarkMode(640, 135) && ps3eye::darkMode(640, 40) == ps3eye::DarkMode(640, 50));
        CHECK(ps3eye::darkFits(1168) && !ps3eye::darkFits(560) && !ps3eye::darkFits(880));  // 8.7 and 13.8: what two damaged ones had
    }
    for (int fps : {60, 90, 120}) {  // Two exposures in turn under a lamp that pulses by 25 % at 100 Hz, wall and lamp shade of 0.3 and 2 times white:
        // no bands and no flicker, though neither exposure is a whole cycle.
        using ps3eye::Camera;
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3);
        Plain s;
        s.denoise = 0, s.demosaic = 0, s.hdr = 1, s.flickerSoft = 0, s.antiFlicker = ps3eye::kFlicker50;
        ps3eye::Processor p;
        p.configure(W, H), p.set(s), p.setLift(1), p.setLight(ps3eye::AutoControl::bandPeriod(s, W, fps), 510);
        uint32_t rnd = 1;
        double sd[2] = {}, raw = 0;
        std::vector<double> rows[2], mean[2];
        for (int n = 0; n < fps * 4; n++) {
            const int lines = n & 1 ? 127 : 508;
            const double perRow = 2 * 3.14159265358979 * 100.0 / fps / 510, x = perRow * lines / 2, left = 0.25 * sin(x) / x;
            for (int y = 0; y < H; y++) {
                const double g = (1 + left * cos(perRow * (n * 510.0 + y - lines / 2.0))) * lines / 508;
                for (int i = 0; i < W; i++) rnd = rnd * 1664525 + 1013904223, bay[y * W + i] = Camera::encoded((int)(ps3eye::Processor::blackIn + (std::min)((i < W / 2 ? 0.3 : 2) * 15360 * g + (n & 1 && i >= W / 2 ? ps3eye::Processor::leftOver(2 * 15360 / 16384.0) : 0), 15360.0) + (int)(rnd >> 25) - 64));
            }
            p.setExposure(lines, n & 1 ? Camera::kShort : Camera::kLong, lines / 508.0f);
            p.begin(ps3eye::Format::RGB24, out.data(), false, n + 1), p.rows(bay.data(), H);
            if (n < fps * 3) continue;
            if (n & 1) raw = left;
            for (int k = 0; k < 2; k++) for (int y = 8; y < H - 8; y += 8) {
                double m = 0;
                for (int v = y; v < y + 8; v++) for (int i = k * W / 2 + 40; i < (k + 1) * W / 2 - 40; i++) m += out[(v * W + i) * 3 + 1];
                rows[k].push_back(m / 8 / (W / 2 - 80));
            }
        }
        for (int k = 0; k < 2; k++) {
            double m = 0, q = 0;
            for (double v : rows[k]) m += v / rows[k].size();
            for (double v : rows[k]) q += (v - m) * (v - m) / rows[k].size();
            sd[k] = sqrt(q);
        }
        printf("two exposures under a pulsing lamp, %d fps: the short one sees %.0f %%; left are %.2f codes on the wall, %.2f where only the short one has detail\n", fps, 100 * raw, sd[0], sd[1]);
        CHECK(sd[0] < 0.6 && sd[1] < 2.3);  // 2.05 here: bright parts go up to white since 28 December, so they have more contrast (before: 1.49)
    }
    ps3eye::Processor::blackIn = ps3eye::kBlackOut;
    for (int lose : {0, 140}) {  // tube light at 640x480 90 fps, 6 % once a mains cycle on the left half, 50.05 Hz: most is taken out
        // within a second after automatic exposure has settled, nothing is done on the right, and a frame nobody asked for does no harm
        const int W = 640, H = 480;
        std::vector<uint8_t> bay(W * H), out(W * H * 3 / 2);
        Plain s;
        s.denoise = 0, s.shading = 0;
        ps3eye::Processor pr[2];
        for (int k = 0; k < 2; k++) s.flickerTube = !k, pr[k].configure(W, H), pr[k].set(s), pr[k].setLight(459, 510);
        uint32_t rnd = 1;
        double sq[2][2] = {}, mean[2][2] = {};  // [with, without][left, right] of row 100's surroundings
        int kept = 0;
        for (int n = 0; n < 270; n++) {
            if (n == lose && lose) continue;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    rnd = rnd * 1664525 + 1013904223;
                    const double g = x < W / 2 ? 1 + 0.06 * cos(2 * 3.14159265358979 * 50.05 / 90 * (n + (y - 229.5) / 510.0) + x / 300.0) * 0.6366 : 1;
                    bay[y * W + x] = ps3eye::Camera::encoded((int)(ps3eye::kBlackOut + 5000 * (std::min)(1.0, 0.1 + 0.03 * n) * g + (int)(rnd >> 24) - 128));
                }
            for (int k = 0; k < 2; k++) {
                pr[k].setExposure(459), pr[k].begin(Format::I420, out.data(), false, n + 1), pr[k].rows(bay.data(), H);
                if (n < 120) continue;
                for (int half = 0; half < 2; half++) {
                    double m = 0;
                    for (int y = 100; y < 120; y++) for (int x = 40; x < 280; x++) m += out[y * W + half * W / 2 + x] / 4800.0;
                    sq[k][half] += m * m, mean[k][half] += m;
                }
            }
            kept += n >= 120;
        }
        double dev[2][2];
        for (int k = 0; k < 2; k++) for (int half = 0; half < 2; half++) dev[k][half] = sqrt((std::max)(sq[k][half] / kept - mean[k][half] * mean[k][half] / kept / kept, 0.0));
        printf("tube light%s: left %.2f -> %.2f codes, right %.2f -> %.2f\n", lose ? ", one frame missed" : "", dev[1][0], dev[0][0], dev[1][1], dev[0][1]);
        CHECK(dev[1][0] > 1 && dev[0][0] < 0.12 * dev[1][0] && dev[0][1] < dev[1][1] + 0.03);
        CHECK(fabs(mean[0][0] - mean[1][0]) < 0.2 * kept);
    }
}

static void selfTest2() {
    ps3eye::Processor::blackIn = ps3eye::kBlackOut;
    ps3eye::Processor::toned = false;
    const int w = 64, h = 16;
    uint8_t bay[w * h], out[w * h * 3];
    ps3eye::Processor p;
    p.configure(w, h);
    memset(bay, 100, sizeof bay);
    for (int v = 0; v < 4; v++) {  // uniform grey stays uniform grey in every format and orientation
        Plain s;
        s.mirror = v & 1, s.flip = v >> 1;
        p.set(s);
        p.process(bay, Format::RGB24, out, v & 1);
        // The camera's rounding is spread over the code before the curve, and rounded again after it: a code either way, the mean exact.
        double grey = 0;
        for (int i = 0; i < w * h * 3; i++) { CHECK(abs(out[i] - 100) <= 1); grey += out[i] / (w * h * 3.0); }
        CHECK(fabs(grey - 100) < 0.2);
        p.process(bay, Format::YUY2, out, false);
        double y = 0;  // 16 + 100 * 219/255 = 101.88: dithered
        for (int i = 0; i < w * h * 2; i++) { CHECK(i & 1 ? abs(out[i] - 128) <= 1 : out[i] >= 101 && out[i] <= 103); y += i & 1 ? 0 : out[i] / (double)(w * h); }
        CHECK(fabs(y - 101.88) < 0.2);
        p.process(bay, Format::I420, out, false);
        for (int i = 0; i < w * h * 3 / 2; i++) CHECK(i < w * h ? out[i] >= 101 && out[i] <= 103 : abs(out[i] - 128) <= 1);
    }
    // A colour pixel lands where mirror/flip say: R of GRBG is at (1,0); upright BGR top row.
    memset(bay, 0, sizeof bay);
    bay[1] = 200;
    Plain s;
    s.demosaic = 0;  // bilinear: no colour spills to where there is none
    p.set(s);
    p.process(bay, Format::RGB24, out, false);
    CHECK(abs(out[1 * 3 + 2] - 200) <= 1 && out[1 * 3 + 0] <= 1);
    s.mirror = 1;
    p.set(s);
    p.process(bay, Format::RGB24, out, false);
    CHECK(abs(out[(w - 2) * 3 + 2] - 200) <= 1);
    // Lens shading: calibrated on a vignetted, tinted white frame, that frame comes out flat.
    const int W = 64, H = 48;
    uint16_t map[ps3eye::kShadeN];
    {
        std::vector<uint8_t> b(W * H), o(W * H * 3);
        const double tint[4] = {1.0, 0.8, 0.6, 1.0};  // G R / B G
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                double r2 = ((x - 31.5) * (x - 31.5) + (y - 23.5) * (y - 23.5)) / (31.5 * 31.5 + 23.5 * 23.5);
                b[y * W + x] = (uint8_t)lround(ps3eye::kBlack + 200 * tint[(y & 1) * 2 + (x & 1)] * (1 - 0.5 * r2));
            }
        ps3eye::ShadingCalibrator cal;
        cal.reset();
        for (int i = 0; i < ps3eye::ShadingCalibrator::kFrames; i++) cal.add(b.data(), W, H);
        CHECK(cal.finish(map) == ps3eye::kCalDone);
        ps3eye::Processor ps;
        ps.configure(W, H);
        Plain s2;
        s2.shading = 1, s2.demosaic = 0, s2.shadingStrength = 100;
        ps.set(s2);
        ps.process(b.data(), Format::RGB24, o.data(), false);  // not calibrated yet: unchanged
        CHECK(o[0] < 150);
        ps.setShading(map);
        ps.process(b.data(), Format::RGB24, o.data(), false);
        const uint8_t *c = &o[(H / 2 * W + W / 2) * 3];
        for (int i = 0; i < W * H * 3; i++) CHECK(abs(o[i] - c[i % 3]) <= 4);
        s2.shadingStrength = 0;  // strength 0: the original again
        ps.set(s2);
        ps.process(b.data(), Format::RGB24, o.data(), false);
        CHECK(o[0] < 150);
        memset(b.data(), 255, W * H);  // clipped and too dark calibrations are refused
        cal.reset();
        cal.add(b.data(), W, H);
        uint16_t junk[ps3eye::kShadeN];
        CHECK(cal.finish(junk) == ps3eye::kCalTooBright);
        memset(b.data(), 12, W * H);
        cal.reset();
        cal.add(b.data(), W, H);
        CHECK(cal.finish(junk) == ps3eye::kCalTooDark);
    }
    // Row by row in uneven steps gives exactly the whole-frame result, in every format and
    // orientation, with the noise filter and shading running on both. The second one
    // does without AVX2, and every other time without SSSE3 too, as on an old processor.
    {
        const bool can = ps3eye::Processor::shuffles, wide = ps3eye::Processor::wide;
        printf("this processor: %s\n", wide ? "AVX2" : can ? "SSSE3" : "SSE2");
        std::vector<uint8_t> b(W * H), o1(W * H * 3), o2(W * H * 3);
        ps3eye::Processor p1, p2;
        p1.configure(W, H), p2.configure(W, H);
        p1.setShading(map), p2.setShading(map);
        for (int v = 0; v < 48; v++) {
            Plain s2;
            s2.mirror = v & 1, s2.flip = (v >> 1) & 1, s2.denoise = (v >> 2) & 1, s2.saturation = 150, s2.gamma = 150, s2.demosaic = v >= 24;
            s2.shading = (v / 3) & 1, s2.shadingStrength = 30 + v;
            Format fm = (Format)(((v % 24) >> 3) % 3);
            p1.set(s2), p2.set(s2);
            for (int k = 0; k < 3; k++) {
                for (int i = 0; i < W * H; i++) b[i] = (uint8_t)((i * 2654435761u + v * 77 + k * 5) >> 24);
                p1.process(b.data(), fm, o1.data(), v & 1);
                ps3eye::Processor::shuffles = can && v & 1, ps3eye::Processor::wide = false;
                p2.begin(fm, o2.data(), v & 1);
                bool done = false;
                for (int r = 0; !done; r = r + 1 + (r * 7 + v) % 9) done = p2.rows(b.data(), r > H ? H : r);
                ps3eye::Processor::shuffles = can, ps3eye::Processor::wide = wide;
                CHECK(o1 == o2);
            }
        }
    }
    // Helpers change nothing in the picture, however the rows come in, and are gone with their processor. NV12 is I420 with u and v in turn.
    {
        auto threads = [] {
            int n = 0;
            THREADENTRY32 t = {sizeof t};
            const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            for (BOOL more = Thread32First(all, &t); more; more = Thread32Next(all, &t)) n += t.th32OwnerProcessID == GetCurrentProcessId();
            CloseHandle(all);
            return n;
        };
        const int W = 640, H = 480, most = ps3eye::Processor::helpers, before = threads();
        for (int hdr = 0; hdr < 2; hdr++) {
            std::vector<uint8_t> b(W * H), o1(W * H * 3 / 2), o2(o1.size()), woven(o1.size());
            ps3eye::Processor alone, helped;
            Plain s;
            s.denoise = 1, s.sharpen = 2, s.vibrance = 40, s.demosaic = 2;
            for (ps3eye::Processor *p : {&alone, &helped}) p->configure(W, H), p->set(s), p->setLight(300, 510, 60);
            for (int n = 0; n < 60; n++) {
                for (int i = 0; i < W * H; i++) b[i] = (uint8_t)((std::min)(20 + (i % W + n * 3) % W / 3 + i / W / 8 + (int)((i * 2654435761u + n * 77777u) >> 28), 255));
                if (hdr) for (ps3eye::Processor *p : {&alone, &helped}) p->setExposure(n & 1 ? 40 : 400, n & 1 ? ps3eye::Camera::kShort : ps3eye::Camera::kLong, n & 1 ? 10.0f : 1.0f, 1, 1.5f, 2, 1);
                ps3eye::Processor::helpers = 0;
                alone.begin(Format::I420, o1.data(), false, n + 1), alone.rows(b.data(), H);
                ps3eye::Processor::helpers = 2;
                helped.begin(Format::NV12, o2.data(), false, n + 1);
                for (int r = 0; r < H;) helped.rows(b.data(), r = (std::min)(H, r + 64 + n * 37 % 400));
                memcpy(woven.data(), o1.data(), W * H);
                for (int i = 0; i < W * H / 4; i++) woven[W * H + 2 * i] = o1[W * H + i], woven[W * H + 2 * i + 1] = o1[W * H * 5 / 4 + i];
                CHECK(woven == o2);
            }
            CHECK(threads() >= before + 2);
        }
        ps3eye::Processor::helpers = most;
        for (int i = 0; i < 100 && threads() > before; i++) Sleep(10);
        CHECK(threads() <= before);
    }
    {  // more contrast leaves no gaps in the histogram, with and without the noise filter, and averages stay right to a tenth of a code
        const int W = 640, H = 480;
        std::vector<uint8_t> b(W * H), o(W * H * 3);
        for (int k = 0; k < 4; k++) {
            ps3eye::Processor pd;
            Plain sd;
            sd.denoise = k & 1, sd.shading = 0;
            if (k & 2) sd.contrast = 150, ps3eye::linkTone(sd, &ps3eye::Settings::contrast);
            pd.configure(W, H), pd.set(sd);
            uint32_t r = 7;
            for (int f = 0; f < 8; f++) {
                for (int i = 0; i < W * H; i++) {  // a ramp with a camera's noise
                    int n = 0;
                    for (int j = 0; j < 4; j++) r ^= r << 13, r ^= r >> 17, r ^= r << 5, n += (int)(r >> 28);
                    b[i] = (uint8_t)(30 + (i % W * 3 + n - 30) / 10);
                }
                pd.process(b.data(), Format::RGB24, o.data(), false);
            }
            int count[256] = {}, worst = 0;
            for (int i = 0; i < W * H; i++) count[o[i * 3 + 1]]++;
            for (int v = 60; v < 180; v++) {
                const double near4 = (count[v - 2] + count[v - 1] + count[v + 1] + count[v + 2]) / 4.0;
                worst = (std::max)(worst, (int)(100 * fabs(count[v] / near4 - 1)));
            }
            printf("histogram%s%s: a code differs from its neighbours by %d %% at most\n", k & 2 ? ", contrast 150" : "", k & 1 ? ", noise filter" : "", worst);
            CHECK(worst < 25);
        }
        std::fill(b.begin(), b.end(), (uint8_t)100);  // 100 lifted: the mean of the picture is the curve's exact value
        ps3eye::Processor pd;
        Plain sd;
        sd.shading = 0, sd.gamma = 107;
        uint16_t fine[3][ps3eye::Processor::kFineN];
        ps3eye::Processor::fineCurve(sd, fine);
        pd.configure(W, H), pd.set(sd), pd.process(b.data(), Format::RGB24, o.data(), false);
        double mean[3] = {};
        for (int i = 0; i < W * H * 3; i++) mean[i % 3] += o[i] / (double)(W * H);
        printf("dither: %.3f %.3f %.3f for %.3f\n", mean[2], mean[1], mean[0], fine[1][1600] / 256.0);
        for (double m : mean) CHECK(fabs(m - fine[1][1600] / 256.0) < 0.05);
    }
    whoTest();
    {  // The camera's JPEG files (made-up here), in pieces that end anywhere; and damaged ones, which must do no harm.
        static const char kFile[] =
        "/9j/2wBDAAQDAwQDAwQEAwQFBAQFBgoHBgYGBg0JCggKDw0QEA8NDw4RExgUERIXEg4PFRwVFxkZGxsbEBQdHx0aHxgaGxr/2wBDAQQFBQYFBgwHBwwaEQ8RGhoaGhoaGhoaGhoaGhoaGhoaGhoaGh"
        "oaGhoaGhoaGhoaGhoaGhoaGhoaGhoaGhoaGhr/wAARCAAQACADASEAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEG"
        "E1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5us"
        "LDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEI"
        "FEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyM"
        "nK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/9oADAMBAAIRAxEAPwDyHR7P7vFegaPZ/d4r4/CUz9Ur0D0DR7P7vFegaPZ/d4r7DCUz5+vQPl/R7P7vFegaPZ/d4r5/CUz9Ar0D0DR7P7vFegaP"
        "Z/d4r7DCUz5+vQP/2Q==";
        std::vector<BYTE> file(2048);
        DWORD len = (DWORD)file.size();
        CHECK(CryptStringToBinaryA(kFile, 0, CRYPT_STRING_BASE64, file.data(), &len, nullptr, nullptr));
        file.resize(len);
        const int W = 64, H = 16;
        std::mt19937 r(3);
        ps3eye::JpegIn j;
        std::vector<uint8_t> out(W * H + 64);
        int worst = 0, whole = 0, refused = 0;
        for (int t = 0; t < 20000; t++) {
            std::vector<BYTE> f = file;
            if (t >= 50) {
                for (int k = 1 + r() % 3; k--;) f[r() % 4 ? 560 + r() % (len - 560) : r() % len] = (BYTE)r();
                if (r() % 4 == 0) f.resize(r() % len);
            }
            std::fill(out.begin(), out.end(), (uint8_t)0xA5);
            j.begin(W, H);
            int rows = 0;
            for (size_t at = 0, n; at < f.size() && rows >= 0; at += n) n = (std::min)((size_t)(1 + r() % 500), f.size() - at), rows = j.feed(f.data() + at, n, out.data());
            CHECK(rows <= H && std::all_of(out.begin() + W * H, out.end(), [](uint8_t v) { return v == 0xA5; }));
            if (t >= 50) { whole += rows == H, refused += rows < 0; continue; }
            CHECK(rows == H);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) worst = (std::max)(worst, abs(out[y * W + x] - (x & 1 ? x & 2 ? 170 - 2 * (x / 4) + 2 * y : 90 + 3 * (x / 4) + y : 60 + 4 * (x / 2) + 2 * y)));
        }
        printf("jpeg: at most %d codes off; of 19950 damaged ones %d refused, %d whole all the same\n", worst, refused, whole);
        CHECK(worst <= 4 && refused > 1000);
        static const char kFine[] =  // the same picture with the finest tables: another way through the decoder
        "/9j/2wBDAAEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQH/2wBDAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQ"
        "EBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQH/wAARCAAQACADASEAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEG"
        "E1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5us"
        "LDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEI"
        "FEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyM"
        "nK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/9oADAMBAAIRAxEAPwD8h/ht4a/49/3f93t9K/QD4beGv+Pf93/d7fSv4/4Iy3+D7v8AL09D/VDiXhr+J+779D9APht4a/49/wB3/d7fSv0A+G3h"
        "r/j3/d/3e30r+wOCMt/g+7/L09D+f+JeGv4n7vv0P5f/AIbeGv8Aj3/d/wB3t9K/QD4beGv+Pf8Ad/3e30r+f+CMt/g+7/L09D/QDiXhr+J+779D9APht4a/49/3f93t9K/QD4beGv8Aj3/d/wB3t9"
        "K/sDgjLf4Pu/y9PQ/n/iXhr+J+779D/9k=";
        file.resize(4096), len = (DWORD)file.size();
        CHECK(CryptStringToBinaryA(kFine, 0, CRYPT_STRING_BASE64, file.data(), &len, nullptr, nullptr));
        worst = 0;
        for (int t = 0; t < 50; t++) {
            std::fill(out.begin(), out.end(), (uint8_t)0xA5);
            j.begin(W, H);
            int rows = 0;
            for (size_t at = 0, n; at < len && rows >= 0; at += n) n = (std::min)((size_t)(1 + r() % 500), (size_t)len - at), rows = j.feed(file.data() + at, n, out.data());
            CHECK(rows == H && std::all_of(out.begin() + W * H, out.end(), [](uint8_t v) { return v == 0xA5; }));
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) worst = (std::max)(worst, abs(out[y * W + x] - (x & 1 ? x & 2 ? 170 - 2 * (x / 4) + 2 * y : 90 + 3 * (x / 4) + y : 60 + 4 * (x / 2) + 2 * y)));
        }
        printf("jpeg, finest tables: at most %d codes off\n", worst);
        CHECK(worst <= 2);
    }
    {  // narrow rows in packets that end anywhere: 32 columns on either side mirror their neighbours, colour for colour
        ps3eye::Camera c;
        std::vector<uint8_t> in(576 * 40), out;
        for (size_t i = 0; i < in.size(); i++) in[i] = (uint8_t)(i * 2654435761u >> 24);
        for (size_t at = 0, len = 4084; at < in.size(); at += len) {
            const uint8_t *p = in.data() + at;
            const int n = c.widen(p, (int)(std::min)(len, in.size() - at));
            CHECK(n % 640 == 0);
            out.insert(out.end(), p, p + n);
        }
        CHECK(out.size() == 640 * 40);
        for (int y = 0; y < 40; y++) for (int x = 0; x < 640; x++) {
            const int k = x < 32 ? 32 - x : x < 608 ? x - 32 : 575 - (x - 607);
            CHECK(out[y * 640 + x] == in[y * 576 + k]);
        }
    }
    for (const auto &[K, R] : {std::pair<int, int>{640, 360}, {640, 400}, {576, 432}, {576, 324}}) {  // showRows and showColumns: exactly the middle of the whole picture, in every format and with everything on, and there before the frame ends
        const int W = 640, H = 480, C = (H - R) / 2, B = (W - K) / 2;
        std::vector<uint8_t> bay(W * H), all(W * H * 3), mid(K * R * 3);
        Plain s;
        s.denoise = 1, s.flip = 1, s.tone = 1;
        ps3eye::Processor whole, part;
        whole.configure(W, H), part.configure(W, H), part.showRows(R), part.showColumns(K);
        whole.set(s), part.set(s);
        for (int n = 0; n < 12; n++) {
            const ps3eye::Format f = n % 3 == 0 ? ps3eye::Format::RGB24 : n % 3 == 1 ? ps3eye::Format::YUY2 : ps3eye::Format::I420;
            const bool up = f == ps3eye::Format::RGB24 && n & 1;
            for (int i = 0; i < W * H; i++) bay[i] = (uint8_t)(40 + i % W / 5 + i / W / 6 + (i * 2654435761u >> 28));
            whole.begin(f, all.data(), up, n + 1), whole.rows(bay.data(), H);
            part.begin(f, mid.data(), up, n + 1);
            int r = 0;
            while (!part.shown()) part.rows(bay.data(), ++r);
            if (n && (r <= H - C || r >= H - C + 24)) { printf("shown at row %d\n", r); CHECK(!"early"); }  // the noise filter's first frame waits for all of it
            const std::vector<uint8_t> then = mid;
            CHECK(r == H || part.rows(bay.data(), H));
            CHECK(mid == then);
            const int each = f == ps3eye::Format::RGB24 ? 3 : f == ps3eye::Format::YUY2 ? 2 : 1;
            for (int y = 0; y < R; y++) CHECK(!memcmp(mid.data() + y * K * each, all.data() + ((C + y) * W + B) * each, K * each));
            if (f == ps3eye::Format::I420) for (int p = 0; p < 2; p++) for (int y = 0; y < R / 2; y++)
                CHECK(!memcmp(mid.data() + K * R + p * K * R / 4 + y * K / 2, all.data() + W * H + p * W * H / 4 + (C / 2 + y) * W / 2 + B / 2, K / 2));
        }
    }
    CHECK(ps3eye::cameraId(L"\\\\?\\usb#vid_1415&pid_2000&mi_00#6&1A2B3C4&1&0000#{4cff9941}") == L"6&1a2b3c4&1&0000" && ps3eye::cameraId(L"x").empty());
    // The sharp demosaic: a colour block keeps its colour, and slanting black bars on grey stay grey (at most half the false colour of bilinear).
    {
        const int W = 64, H = 48;
        std::vector<uint8_t> b(W * H), o(W * H * 3);
        double tint[2] = {};
        for (int method : {0, 1}) {
            ps3eye::Processor p1;
            Plain s1;
            s1.denoise = 0, s1.demosaic = method;
            p1.configure(W, H), p1.set(s1);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) b[y * W + x] = (x + y / 8) % 10 < 4 ? 30 : 180;
            p1.process(b.data(), Format::RGB24, o.data(), false);
            for (int i = 0; i < W * H; i++) tint[method] += abs(o[i * 3] - o[i * 3 + 1]) + abs(o[i * 3 + 2] - o[i * 3 + 1]);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) b[y * W + x] = (y & 1) ? (x & 1 ? 90 : 40) : (x & 1 ? 200 : 90);
            p1.process(b.data(), Format::RGB24, o.data(), false);
            for (int i = 0; i < W * H; i++) CHECK(abs(o[i * 3] - 40) <= 2 && abs(o[i * 3 + 1] - 90) <= 2 && abs(o[i * 3 + 2] - 200) <= 2);
        }
        printf("false colour at bars: %.1f -> %.1f codes\n", tint[0] / W / H / 2, tint[1] / W / H / 2);
        CHECK(tint[1] < tint[0] / 2);
        // Slanting bars in two colours that differ in red most: how far the whole picture is off.
        double off[2] = {};
        const uint8_t two[2][3] = {{205, 120, 90}, {70, 60, 50}};
        for (int method : {0, 1}) {
            ps3eye::Processor p1;
            Plain s1;
            s1.denoise = 0, s1.demosaic = method;
            p1.configure(W, H), p1.set(s1);
            auto is = [&](int x, int y, int c) { return (int)two[(x + y / 3) % 12 < 6][c]; };
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) b[y * W + x] = (uint8_t)is(x, y, ((x ^ y) & 1) == 0 ? 1 : y & 1 ? 2 : 0);
            p1.process(b.data(), Format::RGB24, o.data(), false);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 3; c++) off[method] += abs(o[(y * W + x) * 3 + 2 - c] - is(x, y, c)) / (3.0 * W * H);
        }
        printf("coloured bars: off by %.2f codes bilinear, %.2f sharp\n", off[0], off[1]);
        CHECK(off[1] < 3.8);  // 3.9 where the green takes all of each pixel's own bend, as until 1.1.25; 5.1 where red and blue follow green one to one too
    }
    {   // Nothing that is done to the finished picture, or to the sound, may make the camera write to its sensor; what is the sensor's own must.
        Plain a, b;
        b.sharpen = 1, b.sharpness = 200, b.sharpLimit = 90, b.brightness = 40, b.saturation = 0, b.autoLevels = 1, b.adjust = 0, b.denoise = 1, b.shading = 0, b.demosaic = 0, b.micStrength = 70;
        CHECK(ps3eye::Camera::sensorsOwn(a) == ps3eye::Camera::sensorsOwn(b));
        for (auto p : {&ps3eye::Settings::exposure, &ps3eye::Settings::hdr, &ps3eye::Settings::darkFrame, &ps3eye::Settings::blue, &ps3eye::Settings::lift, &ps3eye::Settings::keepBright})
            { b = a, b.*p ^= 1; CHECK(ps3eye::Camera::sensorsOwn(a) != ps3eye::Camera::sensorsOwn(b)); }
    }
    {   // 320 x 240: a picture seen by the sensor's own groups of four (see Processor::place) must come out as it is. The other layout, with the colours
        // evenly spaced, shows that the test notices: that one is now moved out of place.
        const int W = 320, H = 240;
        double off[2] = {};
        auto scene = [](double x, double y) { return 120 + 60 * sin(x * 0.35 + y * 0.15) * cos(y * 0.3); };  // in the sensor's own pixels
        auto four = [&](double c, double r) { return (scene(c, r) + scene(c + 2, r) + scene(c, r + 2) + scene(c + 2, r + 2)) / 4; };
        for (int even = 0; even < 2; even++) {
            std::vector<uint8_t> b(W * H), o(W * H * 3);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const double c = 2 * x + (even ? 0.5 : x & 1), r = 2 * y - (even ? 0.5 : y & 1);
                b[y * W + x] = (uint8_t)lround(four(c, r));
            }
            ps3eye::Processor p1;
            Plain s1;
            s1.denoise = 0;
            p1.configure(W, H), p1.set(s1);
            p1.process(b.data(), Format::RGB24, o.data(), false);
            for (int y = 8; y < H - 8; y++) for (int x = 8; x < W - 8; x++) for (int c = 0; c < 3; c++) off[even] += pow(o[(y * W + x) * 3 + c] - four(2 * x + 0.5, 2 * y - 0.5), 2) / (3.0 * (W - 16) * (H - 16));
        }
        printf("320 x 240: off by %.2f codes, %.2f if the sensor's colours were evenly spaced\n", sqrt(off[0]), sqrt(off[1]));
        CHECK(off[0] * 4 < off[1]);
    }
    {   // Where nothing moves the noise filter must leave fine coloured detail alone: 40 noisy pictures against a clean one.
        const int W = 320, H = 240;
        std::vector<uint8_t> clean(W * H), b(W * H), o(W * H * 3), is(W * H * 3);
        srand(5);
        std::vector<int> cell(W * H / 4);
        for (int &c : cell) c = rand() % 60 - 30;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) clean[y * W + x] = (uint8_t)(100 + cell[y / 2 * (W / 2) + x / 2] * (((x ^ y) & 1) ? 1 : 0));  // red and blue
        Plain s1;
        s1.denoise = 0;
        ps3eye::Processor p0, p1;
        p0.configure(W, H), p0.set(s1), p0.process(clean.data(), Format::RGB24, is.data(), false);
        s1.denoise = 1, s1.denoiseAuto = 0, s1.denoiseStrength = 50;
        p1.configure(W, H), p1.set(s1);
        for (int n = 0; n < 40; n++) {
            for (int i = 0; i < W * H; i++) { double g = -6; for (int k = 0; k < 12; k++) g += rand() / (double)RAND_MAX; b[i] = (uint8_t)lround(clean[i] + 5 * g); }
            p1.process(b.data(), Format::RGB24, o.data(), false);
        }
        double both = 0, own = 0, off = 0;
        for (int i = 0; i < W * H; i++) for (int c : {0, 2}) { const double t = is[i * 3 + c] - is[i * 3 + 1], v = o[i * 3 + c] - o[i * 3 + 1]; both += t * v, own += t * t, off += (v - t) * (v - t); }
        printf("still picture after 40 frames: %.0f %% of the coloured detail kept, off by %.2f codes\n", 100 * both / own, sqrt(off / (2.0 * W * H)));
        CHECK(both > 0.75 * own);
    }
    // LumaSharpen does what the shader does: the four looks between pixels of each pattern, written out, on the picture without it.
    for (int pattern = 1; pattern <= 3; pattern++) {
        const int W = 64, H = 48;
        std::vector<uint8_t> b(W * H), was(W * H * 3), is(W * H * 3);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) b[y * W + x] = (uint8_t)(128 + 60 * sin(x * 0.9 + y * 0.3) + 40 * sin(y * 0.8 - x * 0.2));
        Plain s1;
        s1.denoise = 0, s1.sharpness = 150, s1.sharpLimit = 60;
        for (int on : {0, 1}) {
            ps3eye::Processor p1;
            s1.sharpen = on ? pattern : 0;
            p1.configure(W, H), p1.set(s1), p1.process(b.data(), Format::RGB24, on ? is.data() : was.data(), false);
        }
        auto luma = [&](double x, double y) {
            const int x0 = (int)floor(x), y0 = (int)floor(y);
            auto at = [&](int i, int j) {
                const uint8_t *q = &was[((std::min)((std::max)(j, 0), H - 1) * W + (std::min)((std::max)(i, 0), W - 1)) * 3];
                return 0.0722 * q[0] + 0.7152 * q[1] + 0.2126 * q[2];
            };
            const double u = x - x0, v = y - y0;
            return (at(x0, y0) * (1 - u) + at(x0 + 1, y0) * u) * (1 - v) + (at(x0, y0 + 1) * (1 - u) + at(x0 + 1, y0 + 1) * u) * v;
        };
        static const double looks[4][4][2] = {{}, {{.5, -.5}, {-.5, -.5}, {.5, .5}, {-.5, .5}}, {{.4, -1.2}, {-1.2, -.4}, {1.2, .4}, {-.4, 1.2}}, {{.5, -1}, {-1, -.5}, {1, .5}, {-.5, 1}}}, part[] = {0, 1, 0.51, 0.666};
        double worst = 0, sum = 0, change = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                double blur = 0;
                for (auto &l : looks[pattern]) blur += luma(x + l[0], y + l[1]) / 4;
                const double add = (std::min)((std::max)((luma(x, y) - blur) * 1.5 * part[pattern], -0.06 * 255), 0.06 * 255);
                for (int c = 0; c < 3; c++) {
                    const int i = (y * W + x) * 3 + c;
                    const double e = fabs(is[i] - (std::min)((std::max)(was[i] + add, 0.0), 255.0));
                    worst = (std::max)(worst, e), sum += e / (3.0 * W * H), change += fabs(add) / (3.0 * W * H);
                }
            }
        // The view of what it adds: 4 times that, on grey, in all three colours.
        {
            std::vector<uint8_t> view(W * H * 3);
            ps3eye::Processor p1;
            p1.configure(W, H), p1.set(s1), p1.onlySharpening = true, p1.process(b.data(), Format::RGB24, view.data(), false);
            double off = 0, seen = 0;
            for (int y = 2; y < H - 2; y++)
                for (int x = 2; x < W - 2; x++) {
                    double blur = 0;
                    for (auto &l : looks[pattern]) blur += luma(x + l[0], y + l[1]) / 4;
                    const double want = 127.5 + 4 * (std::min)((std::max)((luma(x, y) - blur) * 1.5 * part[pattern], -0.06 * 255), 0.06 * 255);
                    for (int c = 0; c < 3; c++) off += fabs(view[(y * W + x) * 3 + c] - want), seen += fabs(want - 127.5);
                }
            CHECK(off < 0.12 * seen);
        }
        printf("LumaSharpen, pattern %d: changes %.2f codes, off by %.2f, at most %.1f\n", pattern, change, sum, worst);
        CHECK(change > 2 && sum < 0.8 && worst < 3);  // both pictures are dithered to whole codes
    }
    // Colour noise: red and blue noise on grey is averaged away, a colour edge that green doesn't have stays where it is.
    {
        const int W = 64, H = 48;
        std::vector<uint8_t> b(W * H), o(W * H * 3);
        ps3eye::Processor p1;
        Plain s1;
        s1.denoise = 1, s1.shading = 0;
        p1.configure(W, H), p1.set(s1);
        uint32_t seed = 1;
        double was = 0, is = 0, left = 0, right = 0;
        for (int f = 0; f < 12; f++) {
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
                    const bool green = ((x ^ y) & 1) == 0;
                    b[y * W + x] = (uint8_t)(100 + (green ? 0 : (int)(seed >> 27) - 16) + (!green && !(y & 1) && x >= W / 2 ? 90 : 0));  // red higher on the right
                }
            p1.process(b.data(), Format::RGB24, o.data(), false);
        }
        for (int y = 8; y < H - 8; y++)
            for (int x = 8; x < W - 8; x++) {
                const double r = o[(y * W + x) * 3 + 2], bl = o[(y * W + x) * 3] - 100;
                if (abs(x - W / 2) > 4) is += bl * bl;  // the edge itself leaves a coloured fringe
                if ((y & 1) && !(x & 1)) was += 4.0 * (b[y * W + x] - 100) * (b[y * W + x] - 100);
                if (x >= W / 2 - 4 && x < W / 2 - 2) left += r / (2 * (H - 16));
                if (x >= W / 2 + 2 && x < W / 2 + 4) right += r / (2 * (H - 16));
            }
        printf("colour noise: %.1f -> %.1f codes; red either side of an edge %.0f, %.0f (100, 190)\n", sqrt(was / ((H - 16) * (W - 16))), sqrt(is / ((H - 16) * (W - 16))), left, right);
        CHECK(is < was / 20 && left < 106 && right > 184);
    }
    // Noise filter: a still picture is averaged, a big change passes at once.
    s = Plain();
    s.denoise = 1;
    p.set(s);
    for (int i = 0; i < 30; i++) {
        for (int j = 0; j < w * h; j++) bay[j] = (uint8_t)(100 + (int)(((j + i * 7919u) * 2654435761u) >> 29) - 4);  // -4..+3, independent per pixel and frame
        p.process(bay, Format::RGB24, out, false);
    }
    for (int i = 0; i < w * h * 3; i++) CHECK(out[i] >= 98 && out[i] <= 102);
    memset(bay, 200, sizeof bay);
    p.process(bay, Format::RGB24, out, false);
    for (int i = 0; i < w * h * 3; i++) CHECK(abs(out[i] - 200) <= 1);
    {  // The noise filter's exact output (it changes with every change to the filter): noise, moving squares, a gradient, black
       // and white areas and pure noise. A change here means the filter's picture changed, on purpose or not.
        for (bool wide : {ps3eye::Processor::wide, false}) {
        const bool can = ps3eye::Processor::wide;
        ps3eye::Processor::wide = wide;
        uint32_t hash = 2166136261u;
        for (int w : {320, 640}) for (int strength : {10, 50, 100}) {
            const int h = w * 3 / 4;
            std::vector<uint8_t> b(w * h), o(w * h * 3);
            ps3eye::Processor pd;
            pd.configure(w, h);
            Plain sd;
            sd.denoise = 1, sd.denoiseStrength = strength, sd.denoiseAuto = strength == 50, sd.demosaic = 0;
            pd.set(sd);
            for (int f = 0; f < 12; f++) {
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++) {
                        const uint32_t r = (uint32_t)(y * w + x + f * 7919) * 2654435761u;
                        const int noise = (int)(r >> 27) - 16, sq = ((x + f * 5) / 24 + y / 24) & 1 ? 45 : 0;
                        const int v = y < h / 8 ? (int)(r >> 24) : y < h / 6 ? 0 : y < h / 5 ? 255 : x * 255 / w + sq + noise * y / h;
                        b[y * w + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
                    }
                pd.process(b.data(), Format::RGB24, o.data(), false);
                for (uint8_t v : o) hash = (hash ^ v) * 16777619u;
            }
        }
        if (hash != 0xAB50B9E9) printf("noise filter output %08X\n", hash);
        CHECK(hash == 0xAB50B9E9);
        ps3eye::Processor::wide = can;
        }
    }
    {  // No ghosting: a square 50 codes above a noisy background, moving 4 px a frame, leaves no
       // trail, while the still background is still averaged.
        std::vector<uint8_t> b(W * H), o(W * H * 3);
        ps3eye::Processor pd;
        pd.configure(W, H);
        Plain sd;
        sd.denoise = 1, sd.denoiseStrength = 100, sd.demosaic = 0;
        pd.set(sd);
        double trail = 0, bg = 0;
        int nt = 0, nb = 0;
        for (int f = 0; f < 40; f++) {
            const int sx = 4 + (f % 10) * 4;  // square at x sx..sx+11, y 16..31
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                    b[y * W + x] = (uint8_t)(100 + ((x >= sx && x < sx + 12 && y >= 16 && y < 32) ? 50 : 0) +
                                             (int)(((y * W + x + f * 7919u) * 2654435761u) >> 29) - 4);  // -4..+3, new each frame
            pd.process(b.data(), Format::RGB24, o.data(), false);
            if (f < 20 || f % 10 == 0) continue;
            for (int y = 18; y < 30; y++)
                for (int x = sx - 4 + 1; x < sx - 1; x++) trail += o[(y * W + x) * 3 + 1] - 100.0, nt++;  // just left behind
            for (int y = 2; y < 12; y++)
                for (int x = 2; x < W - 2; x++) bg += fabs(o[(y * W + x) * 3 + 1] - 99.5), nb++;  // the noise averages -0.5
        }
        printf("noise filter: trail %.2f codes, still background error %.2f codes (raw 2)\n", trail / nt, bg / nb);
        CHECK(trail / nt < 3 && bg / nb < 1.2);
    }
}

static void saveBmp(const char *path, int w, int h, const uint8_t *bgrBottomUp) {
    BITMAPFILEHEADER fh = {0x4D42, DWORD(sizeof fh + sizeof(BITMAPINFOHEADER) + w * h * 3), 0, 0,
                           DWORD(sizeof fh + sizeof(BITMAPINFOHEADER))};
    BITMAPINFOHEADER ih = {sizeof ih, w, h, 1, 24, BI_RGB};
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fwrite(&fh, sizeof fh, 1, fp);
    fwrite(&ih, sizeof ih, 1, fp);
    fwrite(bgrBottomUp, 1, (size_t)w * h * 3, fp);
    fclose(fp);
}

static DWORD pageFaults() {
    PROCESS_MEMORY_COUNTERS c = {sizeof c};
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    return c.PageFaultCount;
}

// Dark frame survey, with the lens fully covered: for each mode, exposure and gain, 32 raw frames (16 below 10 fps).
// Measures the black level per Bayer colour, temporal noise (per pixel over time), fixed-pattern noise (the
// per-pixel mean's spread), row banding (row means over time), column pattern, hot pixels, and the strongest
// periodic interference in the row means (a frequency in Hz, from the line rate). Writes dark.csv, and the
// mean frames (x16, 16-bit PGM) at full exposure with gain 63 and at short exposure with gain 0.
static void savePgm16(const char *path, int w, int h, const std::vector<double> &mean) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5\n%d %d\n65535\n", w, h);
    for (double v : mean) {
        int q = (int)lround(v * 16);
        q = q < 0 ? 0 : q > 65535 ? 65535 : q;
        fputc(q >> 8, f), fputc(q & 255, f);
    }
    fclose(f);
}

// One raw frame as an 8-bit PGM: the camera's Bayer GRBG bytes exactly as they arrived (lossless).
static void savePgm8(const char *path, int w, int h, const uint8_t *b) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5\n%d %d\n255\n", w, h);
    fwrite(b, 1, (size_t)w * h, f);
    fclose(f);
}

static void writeRawReadme(const char *dir, const char *what) {
    char path[MAX_PATH];
    sprintf(path, "%s\\raw\\README.txt", dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "PS3 Eye raw frames (%s).\n\n"
               "Each folder is one camera setting: WIDTHxHEIGHT-FPSfps-eEXPOSURE-gGAIN. Exposure is in steps of two sensor lines, 0-255\n"
               "(sensor lines / 2; exposure_ms in the CSV next to this folder), gain the 0-63 value. White balance gains\n"
               "were all 128 (neutral), the sensor's own automatic modes and anti-flicker off.\n\n"
               "frame-NN.pgm: 8-bit binary PGM, width x height, the raw Bayer mosaic exactly as the camera sent it\n"
               "(no black level removed, no processing). Pattern GRBG: even rows G R G R, odd rows B G B G.\n"
               "The picture is upright and not mirrored, as the sensor sees the scene; the finished picture is mirrored only\n"
               "with the Mirror setting (on by default).\n"
               "Frames are consecutive or nearly so (a few may be skipped while the tool computes).\n", what);
    fclose(f);
}

static void darkSurvey(const char *dir) {
    CreateDirectoryA(dir, nullptr);
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use (error %lu)\n", GetLastError()); return; }
    char path[MAX_PATH];
    sprintf(path, "%s\\raw", dir);
    CreateDirectoryA(path, nullptr);
    writeRawReadme(dir, "dark frames: lens covered with foil in a bottle cap and heavy cloth");
    sprintf(path, "%s\\dark.csv", dir);
    FILE *csv = fopen(path, "w");
    if (!csv) { printf("cannot write %s\n", path); return; }
    fprintf(csv, "width,fps,exposure,gain,exposure_ms,frames,mean_g1,mean_r,mean_b,mean_g2,temporal_sd,fpn_sd,row_temporal_sd,"
                 "column_fpn_sd,hot16,hot64,peak1_hz,peak1_amp,peak2_hz,peak2_amp,peak3_hz,peak3_amp,spectrum_median_amp\n");
    struct Mode { int w, fps; bool grid; };
    const Mode modes[] = {{640, 120, true}, {640, 100, false}, {640, 90, false}, {320, 375, true}, {320, 300, false}, {320, 250, false}, {320, 225, false}, {640, 75, true}, {640, 60, false}, {640, 50, false}, {640, 40, false}, {640, 30, true}, {640, 25, false},
                          {640, 20, false}, {640, 15, false}, {640, 10, false}, {320, 187, true}, {320, 150, false},
                          {320, 137, false}, {320, 125, false}, {320, 100, false}, {320, 90, false}, {320, 75, false},
                          {320, 60, false}, {320, 50, false}, {320, 40, false}, {320, 37, false}, {320, 30, false}, {320, 15, false}};
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0;  // what the sensor sends: these frames make the dark maps
    for (const Mode &m : modes) {
        s.exposure = 510, s.gain = 0;
        cam.setSettings(s);
        if (!cam.start(m.w, m.fps)) { printf("start %d@%d failed\n", m.w, m.fps); continue; }
        const int w = cam.width(), h = cam.height(), np = w * h, lines = cam.frameLines();
        std::vector<std::pair<int, int>> eg;  // exposure, gain
        if (m.grid) { for (int e : {255, 64, 8}) for (int g : {0, 16, 32, 63}) eg.push_back({e, g}); }
        else eg = {{255, 0}, {255, 63}};
        std::vector<double> sum(np), sq(np), mean(np), rowPow(h / 2 + 1), rowM(h);
        std::vector<double> rowSum(h), rowSq(h), re(h), im(h);
        for (auto [e, g] : eg) {
            s.exposure = 2 * e, s.gain = ps3eye::gainStep(g);
            cam.setSettings(s);
            int64_t q;
            for (int i = 0; i < 4; i++) cam.takeFrame(&q, 1000);  // the new exposure and gain take a frame or two
            const int frames = cam.fps() < 10 ? 16 : 32, keep = m.grid ? 16 : 8;  // frames saved raw
            char sub[MAX_PATH];
            sprintf(sub, "%s\\raw\\%dx%d-%dfps-e%d-g%d", dir, w, h, cam.fps(), e, g);
            CreateDirectoryA(sub, nullptr);
            std::fill(sum.begin(), sum.end(), 0), std::fill(sq.begin(), sq.end(), 0);
            std::fill(rowPow.begin(), rowPow.end(), 0), std::fill(rowSum.begin(), rowSum.end(), 0), std::fill(rowSq.begin(), rowSq.end(), 0);
            int got = 0;
            for (int f = 0; f < frames; f++) {
                const uint8_t *b = cam.takeFrame(&q, 1000);
                if (!b) break;
                if (got < keep) {
                    sprintf(path, "%s\\frame-%02d.pgm", sub, got);
                    savePgm8(path, w, h, b);
                }
                got++;
                for (int i = 0; i < np; i++) sum[i] += b[i], sq[i] += (double)b[i] * b[i];
                double par[2] = {};  // row means, minus each row parity's mean (the two parities hold different colours)
                for (int y = 0; y < h; y++) {
                    long t = 0;
                    for (int x = 0; x < w; x++) t += b[(size_t)y * w + x];
                    rowM[y] = (double)t / w, par[y & 1] += rowM[y] * 2 / h;
                }
                for (int y = 0; y < h; y++) rowM[y] -= par[y & 1], rowSum[y] += rowM[y], rowSq[y] += rowM[y] * rowM[y];
                for (int k = 1; k <= h / 2; k++) {  // DFT of the row means: interference that varies along the readout
                    double c = 0, sn = 0, wk = 2 * 3.141592653589793 * k / h;
                    for (int y = 0; y < h; y++) c += rowM[y] * cos(wk * y), sn += rowM[y] * sin(wk * y);
                    rowPow[k] += (c * c + sn * sn);
                }
            }
            if (got < 4) { printf("%d@%d: frames stopped\n", m.w, m.fps); break; }
            double chan[4] = {}, tvar = 0;
            for (int i = 0; i < np; i++) {
                mean[i] = sum[i] / got;
                tvar += fmax(0, sq[i] / got - mean[i] * mean[i]) * got / (got - 1.0);
                chan[(i / w & 1) * 2 + (i % w & 1)] += mean[i] * 4 / np;
            }
            double fpn = 0, hot16 = 0, hot64 = 0;
            for (int c = 0; c < 4; c++) {  // per Bayer colour: spread of the per-pixel means, and pixels far above the median
                std::vector<double> v;
                for (int y = c / 2; y < h; y += 2) for (int x = c % 2; x < w; x += 2) v.push_back(mean[(size_t)y * w + x]);
                std::vector<double> sorted = v;
                std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
                double med = sorted[sorted.size() / 2], vs = 0;
                for (double x : v) vs += (x - chan[c]) * (x - chan[c]), hot16 += x > med + 16, hot64 += x > med + 64;
                fpn += vs / v.size() / 4;
            }
            double rowT = 0;
            for (int y = 0; y < h; y++) { double mm = rowSum[y] / got; rowT += fmax(0, rowSq[y] / got - mm * mm) / h; }
            std::vector<double> colM(w, 0);  // column pattern: column means of the mean frame, per column parity
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) colM[x] += mean[(size_t)y * w + x] / h;
            double cp[2] = {}, colV = 0;
            for (int x = 0; x < w; x++) cp[x & 1] += colM[x] * 2 / w;
            for (int x = 0; x < w; x++) colV += (colM[x] - cp[x & 1]) * (colM[x] - cp[x & 1]) / w;
            // Amplitude per bin (codes, a sine's peak), its frequency from the line rate, the three strongest.
            const double lineHz = (double)cam.fps() * lines;
            std::vector<std::pair<double, int>> amp;
            for (int k = 1; k <= h / 2; k++) amp.push_back({2 * sqrt(rowPow[k] / got) / h, k});
            std::vector<double> amps;
            for (auto &a : amp) amps.push_back(a.first);
            std::nth_element(amps.begin(), amps.begin() + amps.size() / 2, amps.end());
            std::sort(amp.rbegin(), amp.rend());
            const double expMs = fmin(2.0 * e, lines - 2.0) / ((double)cam.fps() * lines) * 1000;  // at most a frame (320x240: 278 lines)
            fprintf(csv, "%d,%d,%d,%d,%.2f,%d,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f,%.0f,%.0f", w, cam.fps(), e, g, expMs, got,
                    chan[0], chan[1], chan[2], chan[3], sqrt(tvar / np), sqrt(fpn), sqrt(rowT), sqrt(colV), hot16, hot64);
            for (int i = 0; i < 3; i++) fprintf(csv, ",%.1f,%.3f", amp[i].second * lineHz / h, amp[i].first);
            fprintf(csv, ",%.3f\n", amps[amps.size() / 2]);
            fflush(csv);
            printf("%3d x %3d %3d fps exp %3d (%5.1f ms) gain %2d: black %.1f, noise %.2f, pattern %.2f, rows %.2f, hot %.0f, peak %.0f Hz %.2f (floor %.2f)\n",
                   w, h, cam.fps(), e, expMs, g, (chan[0] + chan[3]) / 2, sqrt(tvar / np), sqrt(fpn), sqrt(rowT), hot16,
                   amp[0].second * lineHz / h, amp[0].first, amps[amps.size() / 2]);
            if ((e == 255 && g == 63) || (e == 8 && g == 0)) {
                sprintf(path, "%s\\dark-%d-%d-e%d-g%d.pgm", dir, w, cam.fps(), e, g);
                savePgm16(path, w, h, mean);
            }
        }
        cam.stop();
    }
    fclose(csv);
    printf("wrote %s\\dark.csv\n", dir);
}

// Dark repeat test, lens covered: does a mode's fixed pattern depend on the exposure itself, or change whenever the
// camera is reprogrammed or restarted? Gain 63; 32-frame mean maps in this order: exposure 255, 8, 255, 8, 64, 255,
// then a stream restart and 255 again. Prints the pattern left when each map is subtracted from the first one.
static void darkRepeat(int width, int fps, const char *list) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual, s.gain = ps3eye::gainStep(63), s.exposure = 510;
    cam.setSettings(s);
    cam.start(width, fps);
    const int w = cam.width(), h = cam.height(), np = w * h;
    auto capture = [&](int e, std::vector<double> &m, double &tv) {
        s.exposure = 2 * e;
        cam.setSettings(s);
        int64_t q;
        for (int i = 0; i < 4; i++) cam.takeFrame(&q, 1000);
        std::vector<double> sq(np, 0);
        m.assign(np, 0);
        int n = 0;
        for (; n < 32; n++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b) break;
            for (int i = 0; i < np; i++) m[i] += b[i], sq[i] += (double)b[i] * b[i];
        }
        tv = 0;
        for (int i = 0; i < np; i++) m[i] /= n, tv += (sq[i] / n - m[i] * m[i]) * n / (n - 1.0) / np;
        tv /= n;  // noise variance left in a 32-frame mean
    };
    auto pattern = [&](const std::vector<double> &a, const std::vector<double> *b, double noise) {  // G1 pixels
        double sum = 0, sq = 0;
        int n = 0;
        for (int y = 0; y < h; y += 2)
            for (int x = 0; x < w; x += 2) {
                double v = a[(size_t)y * w + x] - (b ? (*b)[(size_t)y * w + x] : 0);
                sum += v, sq += v * v, n++;
            }
        return sqrt(fmax(0, sq / n - (sum / n) * (sum / n) - noise));
    };
    std::vector<double> first, m;
    double t0, t;
    capture(255, first, t0);
    printf("%dx%d at %d fps, gain 63. Pattern of the first map (exposure 255): %.2f codes\n", w, h, cam.fps(), pattern(first, nullptr, t0));
    if (list) {  // a sweep: each map against the previous one (is the change gradual or a jump?)
        std::vector<double> prev = first;
        double tp = t0;
        for (const char *c = list; *c; c = strchr(c, ',') ? strchr(c, ',') + 1 : c + strlen(c)) {
            int e = atoi(c);
            capture(e, m, t);
            printf("  exposure %3d: left after subtracting the previous map %.2f, the first %.2f\n", e, pattern(m, &prev, t + tp), pattern(m, &first, t + t0));
            prev = m, tp = t;
        }
        cam.stop();
        return;
    }
    for (int e : {8, 255, 8, 64, 255, -1}) {
        if (e < 0) { cam.stop(); cam.start(width, fps); e = 255; printf("  (stream restarted)\n"); }
        capture(e, m, t);
        printf("  exposure %3d: pattern %.2f, left after subtracting the first map %.2f\n", e, pattern(m, nullptr, t), pattern(m, &first, t + t0));
    }
    cam.stop();
}

// Dark white balance test, lens covered: does the dark pattern of each Bayer colour scale with its white balance
// gain register? 640x480 at 60 fps, gain 63, exposure 255: neutral (128, 128, 128) against red 64, blue 255.
static void darkWb() {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual, s.gain = ps3eye::gainStep(63), s.exposure = 510;
    cam.setSettings(s);
    cam.start(640, 60);
    const int w = 640, h = 480, np = w * h;
    auto capture = [&](int r, int g, int b, std::vector<double> &m) {
        s.red = r, s.green = g, s.blue = b;
        cam.setSettings(s);
        int64_t q;
        for (int i = 0; i < 4; i++) cam.takeFrame(&q, 1000);
        m.assign(np, 0);
        for (int n = 0; n < 32; n++) {
            const uint8_t *f = cam.takeFrame(&q, 1000);
            for (int i = 0; f && i < np; i++) m[i] += f[i] / 32.0;
        }
    };
    std::vector<double> a, b;
    capture(128, 128, 128, a);
    capture(64, 128, 255, b);
    const char *names[4] = {"green (red rows)", "red", "blue", "green (blue rows)"};
    for (int c = 0; c < 4; c++) {  // per Bayer colour: mean, and the pattern's slope b on a
        double ma = 0, mb = 0, n = 0;
        for (int y = c / 2; y < h; y += 2) for (int x = c % 2; x < w; x += 2) ma += a[(size_t)y * w + x], mb += b[(size_t)y * w + x], n++;
        ma /= n, mb /= n;
        double sab = 0, saa = 0, sbb = 0;
        for (int y = c / 2; y < h; y += 2)
            for (int x = c % 2; x < w; x += 2) {
                double da = a[(size_t)y * w + x] - ma, db = b[(size_t)y * w + x] - mb;
                sab += da * db, saa += da * da, sbb += db * db;
            }
        printf("%-18s mean %.1f -> %.1f, pattern slope %.2f, correlation %.3f\n", names[c], ma, mb, sab / saa, sab / sqrt(saa * sbb));
    }
    cam.stop();
}

// Runs raw Bayer frames from a file (W x W*3/4 bytes each) through the picture processing as an app gets it, noise filter at
// `strength` (0: off), and writes top-down BGR frames. For comparing filters on recordings.
static int replay(const char *in, int w, int strength, const char *out, int demosaic) {
    ps3eye::Processor::blackIn = ps3eye::kBlackOut;  // recordings from before 24 December
    FILE *f = fopen(in, "rb"), *g = fopen(out, "wb");
    if (!f || !g) { printf("cannot open %s or %s\n", in, out); return 1; }
    const int h = w * 3 / 4;
    std::vector<uint8_t> b((size_t)w * h), o((size_t)w * h * 3);
    Plain s;
    s.denoise = strength > 0, s.denoiseStrength = strength, s.mirror = 0, s.shading = 0;
    ps3eye::Processor p;
    s.demosaic = demosaic;
    p.configure(w, h), p.set(s);
    int n = 0;
    LARGE_INTEGER q0, q1, fq;
    QueryPerformanceFrequency(&fq);
    double ms = 0;
    for (; fread(b.data(), 1, b.size(), f) == b.size(); n++) {
        QueryPerformanceCounter(&q0);
        p.process(b.data(), ps3eye::Format::RGB24, o.data(), false);
        QueryPerformanceCounter(&q1);
        ms += 1000.0 * (q1.QuadPart - q0.QuadPart) / fq.QuadPart;
        fwrite(o.data(), 1, o.size(), g);
    }
    fclose(f), fclose(g);
    printf("%d frames, %.2f ms each\n", n, n ? ms / n : 0);
    return 0;
}

// Noise sweep, lens covered: which sensor settings give the cleanest dark picture? Each case changes one thing against
// the driver's own settings and starts from a full sensor reset (the camera is opened again). 48 raw frames each at gain
// 63 and 16. Prints and saves (sweep.csv) the real frame rate, black level, share of pixels cut off at 0, noise over
// time, fixed pattern, column stripes and how much the whole frame's level jumps; keeps 16 raw frames per case.
// dir null: a try-out without the covered-lens check that saves nothing.
static void noiseSweep(const char *dir, int which) {
    typedef ps3eye::Camera::TestReg R;
    struct Case { const char *name; int w, fps, exposure; std::vector<R> regs; bool mic; };
    auto clock = [](uint8_t pll, uint8_t div, uint8_t e5) {  // PLL bits (1: 4x, 2: 6x, 3: 8x), divider, bridge clock divider - 1
        return std::vector<R>{{false, 0x11, (uint8_t)(div - 1), 0xFF}, {false, 0x0D, (uint8_t)(pll << 6 | 1), 0xFF}, {true, 0xE5, e5, 0xFF}};
    };
    auto target = [](uint8_t v) { return std::vector<R>{{false, 0x42, v, 0xFF}, {false, 0x43, v, 0xFF}, {false, 0x44, v, 0xFF}, {false, 0x45, v, 0xFF}}; };
    auto with = [&](uint8_t t, std::vector<R> more) { auto v = target(t); v.insert(v.end(), more.begin(), more.end()); return v; };
    // Second sweep: at the raised black level of dark frame subtraction, what else lowers noise or pattern?
    const std::vector<Case> cases2 = {
        {"60-as-before", 640, 60, 254, {}},  // first: its black level shows whether the lens is covered
        {"60-base", 640, 60, 254, target(0x88)},
        {"60-target-90", 640, 60, 254, target(0x90)},
        {"60-defects-on", 640, 60, 254, with(0x88, {{false, 0x64, 0x03, 0x03}})},
        {"60-black-no-analog", 640, 60, 254, with(0x88, {{false, 0x3E, 0x00, 0x20}})},
        {"60-black-no-adc", 640, 60, 254, with(0x88, {{false, 0x3E, 0x00, 0x40}})},
        {"60-black-per-colour", 640, 60, 254, with(0x88, {{false, 0x3F, 0x0F, 0x0F}})},
        {"60-exposure-128", 640, 60, 128, target(0x88)},
        {"60-exposure-16", 640, 60, 16, target(0x88)},
        {"60-base-again", 640, 60, 254, target(0x88)},
        {"75-base", 640, 75, 254, target(0x88)},
        {"75-exposure-253", 640, 75, 253, target(0x88)},
        {"75-exposure-240", 640, 75, 240, target(0x88)},
        {"75-exposure-192", 640, 75, 192, target(0x88)},
        {"75-exposure-128", 640, 75, 128, target(0x88)},
        {"75-exposure-64", 640, 75, 64, target(0x88)},
        {"75-pll1", 640, 75, 254, with(0x88, clock(0, 1, 0))},
        {"75-base-again", 640, 75, 254, target(0x88)},
        {"30-base", 640, 30, 254, target(0x88)},
        {"320-187-base", 320, 187, 138, target(0x88)},
        {"320-187-pll1", 320, 187, 138, with(0x88, clock(0, 1, 0))},
    };
    const std::vector<Case> cases1 = {
        // "as-now" was PLL 6x at 75, 30 and 187 fps in the first versions
        {"75-as-now", 640, 75, 255, clock(2, 2, 2)},
        {"75-pll4-div1", 640, 75, 255, clock(1, 1, 3)},
        {"75-pll6-div1", 640, 75, 255, clock(2, 1, 5)},
        {"75-as-now-again", 640, 75, 255, clock(2, 2, 2)},
        {"75-exposure-254", 640, 75, 254, clock(2, 2, 2)},
        {"75-exposure-128", 640, 75, 128, clock(2, 2, 2)},
        {"75-pll4-exposure-254", 640, 75, 254, clock(1, 1, 3)},
        {"75-pll4-exposure-128", 640, 75, 128, clock(1, 1, 3)},
        {"30-as-now", 640, 30, 255, clock(2, 5, 2)},
        {"30-pll4-div2", 640, 30, 255, clock(1, 2, 4)},
        {"320-187-as-now", 320, 187, 255, clock(2, 2, 2)},
        {"320-187-pll4-div1", 320, 187, 255, clock(1, 1, 3)},
        {"320-187-pll4-exp-138", 320, 187, 138, clock(1, 1, 3)},  // 276 of the 278 lines
        {"60-as-now", 640, 60, 255, {}},
        {"60-black-control-off", 640, 60, 255, {{false, 0x3E, 0x00, 0x80}}},
        {"60-black-only-on-gain", 640, 60, 255, {{false, 0x3E, 0x04, 0x04}}},
        {"60-black-target-82", 640, 60, 255, target(0x82)},  // 0x80 as now; 0x90 is far too high (83 at gain 63)
        {"60-black-target-84", 640, 60, 255, target(0x84)},
        {"60-black-target-88", 640, 60, 255, target(0x88)},
        {"60-ad-offset-128", 640, 60, 255, {{false, 0x40, 0x08, 0x08}}},
        {"60-gamma-off", 640, 60, 255, {{false, 0x64, 0x00, 0x04}}},
        {"60-drive-1x", 640, 60, 255, {{false, 0x09, 0x00, 0x03}}},
        {"60-drive-4x", 640, 60, 255, {{false, 0x09, 0x03, 0x03}}},
        {"60-red-led-off", 640, 60, 255, {{true, 0x23, 0x00, 0x80}}},
        {"60-microphone-on", 640, 60, 255, {}, true},
        {"60-as-now-again", 640, 60, 255, {}},
        {"75-as-now-last", 640, 75, 255, clock(2, 2, 2)},
    };
    // Third sweep: the frame timing, and each exposure step near the longest one.
    std::vector<Case> cases3 = {
        {"60-as-before", 640, 60, 254, {}},
        {"75-base", 640, 75, 254, target(0x88)},
        {"75-longer-rows", 640, 75, 254, with(0x88, {{false, 0x2B, 56, 0xFF}})},     // 784 + 56 clocks a row: 70 fps
        {"75-more-rows", 640, 75, 254, with(0x88, {{false, 0x2D, 36, 0xFF}})},       // 510 + 36 rows: 70 fps
        {"75-dummy-rows", 640, 75, 254, with(0x88, {{false, 0x33, 36, 0xFF}})},
        {"60-longer-rows", 640, 60, 254, with(0x88, {{false, 0x2B, 112, 0xFF}})},    // 52.5 fps
        {"60-half-height", 640, 60, 254, with(0x88, {{false, 0x1A, 0x78, 0xFF}})},   // 240 rows read: is a frame shorter?
        {"60-half-width", 640, 60, 254, with(0x88, {{false, 0x18, 0x50, 0xFF}})},    // 320 pixels of each row
        {"320-187-longer-rows", 320, 187, 138, with(0x88, {{false, 0x2B, 56, 0xFF}})},
    };
    static const char *const names[] = {"-exposure-250", "-exposure-251", "-exposure-252", "-exposure-253", "-exposure-254", "-exposure-255"};
    std::vector<std::string> kept;
    kept.reserve(12);
    for (int f : {75, 60}) for (int e = 250; e <= 255; e++) kept.push_back(std::to_string(f) + names[e - 250]), cases3.push_back({kept.back().c_str(), 640, f, e, target(0x88)});
    const std::vector<Case> &cases = which == 3 ? cases3 : which == 2 ? cases2 : cases1;
    auto devs = testDevices();
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0;
    char path[MAX_PATH];
    const int frames = 48;
    std::vector<uint8_t> raw((size_t)640 * 480 * frames);  // stored first, computed afterwards, so no frame is skipped
    FILE *csv = nullptr;
    if (dir) {
        CreateDirectoryA(dir, nullptr);
        sprintf(path, "%s\\sweep.csv", dir);
        if (!(csv = fopen(path, "w"))) { printf("cannot write %s\n", path); return; }
        fprintf(csv, "case,gain,fps,bad_frames,frames,black,zero_percent,noise,pattern,columns,frame_jump\n");
    }
    printf("%-24s gain    fps bad  black  zero%%  noise pattern columns  jump\n", "case");
    for (const Case &c : cases) {
        ps3eye::Camera::testRegs = c.regs;
        ps3eye::Camera cam;
        if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); break; }
        HWAVEIN mic = nullptr;
        if (c.mic) {  // the camera's own microphones: only started, never read
            for (UINT i = 0; i < waveInGetNumDevs() && !mic; i++) {
                WAVEINCAPSW caps;
                WAVEFORMATEX f = {WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
                if (!waveInGetDevCapsW(i, &caps, sizeof caps) && wcsstr(caps.szPname, L"PS3 Eye") && waveInOpen(&mic, i, &f, 0, 0, CALLBACK_NULL)) mic = nullptr;
            }
            if (!mic || waveInStart(mic)) { printf("%-24s skipped: the camera's microphone did not open\n", c.name); if (mic) waveInClose(mic); continue; }
        }
        s.exposure = 2 * c.exposure, s.gain = ps3eye::gainStep(63);
        cam.setSettings(s);
        bool ok = cam.start(c.w, c.fps);
        const int w = cam.width(), h = cam.height(), np = w * h;
        for (int g : {63, 16}) {
            if (!ok) break;
            s.gain = ps3eye::gainStep(g);
            cam.setSettings(s);
            int64_t q, q0 = 0, q1 = 0;
            for (int i = 0; i < 10; i++) cam.takeFrame(&q, 1000);  // gain and the black level control settle
            const uint64_t bad = cam.badFrames, began = GetTickCount64();
            int n = 0;
            for (; n < frames; n++) {
                const uint8_t *b = cam.takeFrame(&q1, 1000);
                if (!b) break;
                if (!n) q0 = q1;
                memcpy(&raw[(size_t)n * np], b, np);
            }
            if (n < 16) { printf("%-24s gain %2d: only %d frames came, %.1f broken ones a second\n", c.name, g, n, (cam.badFrames - bad) * 1000.0 / (GetTickCount64() - began)); ok = false; break; }
            const uint64_t lost = cam.badFrames - bad;
            LARGE_INTEGER fq;
            QueryPerformanceFrequency(&fq);
            const NoiseStats r = noiseStats(raw.data(), w, h, n);
            const double fps = (n - 1.0) * fq.QuadPart / (q1 - q0);
            printf("%-24s  %2d  %6.2f %3llu %6.2f %6.1f %6.2f %7.2f %7.2f %5.2f\n", c.name, g, fps, lost, r.black, r.zero, r.noise, r.pattern, r.columns, r.jump);
            if (!dir) continue;
            if (&c == &cases[0] && g == 63 && r.black > 28) {  // 14 to 20 when covered, at any frame rate
                printf("The lens is not covered well enough (black level %.0f). Nothing measured.\n", r.black);
                fclose(csv);
                return;
            }
            fprintf(csv, "%s,%d,%.3f,%llu,%d,%.3f,%.2f,%.3f,%.3f,%.3f,%.3f\n", c.name, g, fps, lost, n, r.black, r.zero, r.noise, r.pattern, r.columns, r.jump);
            fflush(csv);
            sprintf(path, "%s\\%s-g%d", dir, c.name, g);
            CreateDirectoryA(path, nullptr);
            const size_t len = strlen(path);
            for (int i = 0; i < 16; i++) sprintf(path + len, "\\frame-%02d.pgm", i), savePgm8(path, w, h, &raw[(size_t)i * np]);
        }
        if (mic) waveInStop(mic), waveInClose(mic);
    }
    ps3eye::Camera::testRegs.clear();
    ps3eye::Camera cam;  // opened once more: the sensor reset leaves none of the test values behind
    if (!devs.empty()) cam.open(devs[0]);
    if (csv) fclose(csv), printf("wrote %s\\sweep.csv\n", dir);
}

// Clock comparison in light, still scene: the PLL 6x clocks of the first versions against today's, at 75, 30 and
// 187 fps. Old, new, old again (what changes between the two old ones is the room, not the clock), then new with dark
// frame subtraction. Same exposure and gain in all four. Saves each case's 48-frame mean (x16) and its first raw frame.
static void clockLight(const char *dir) {
    typedef ps3eye::Camera::TestReg R;
    auto clock = [](uint8_t div, uint8_t e5) {
        return std::vector<R>{{false, 0x11, (uint8_t)(div - 1), 0xFF}, {false, 0x0D, 0x81, 0xFF}, {true, 0xE5, e5, 0xFF}};
    };
    struct Mode { int w, fps; std::vector<R> old; };
    const Mode modes[] = {{640, 75, clock(2, 2)}, {640, 30, clock(5, 2)}, {320, 187, clock(2, 2)}};
    auto devs = testDevices();
    char path[MAX_PATH];
    CreateDirectoryA(dir, nullptr);
    sprintf(path, "%s\\light.csv", dir);
    FILE *csv = fopen(path, "w");
    if (!csv) { printf("cannot write %s\n", path); return; }
    fprintf(csv, "width,fps,case,gain,exposure,real_fps,bad_frames,longest_gap_ms,level,noise,clipped_percent\n");
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128;
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    for (const Mode &m : modes) {
        int expo[3] = {};  // chosen by the first case, kept by the others
        for (const char *name : {"old", "new", "old2", "new-dark"}) {
            ps3eye::Camera::testRegs = name[0] == 'o' ? m.old : std::vector<R>{};
            s.darkFrame = !strcmp(name, "new-dark"), s.exposure = 128, s.gain = 0;
            ps3eye::Camera cam;
            if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); goto done; }
            cam.setSettings(s);
            if (!cam.start(m.w, m.fps)) { printf("%d at %d fps did not start\n", m.w, m.fps); goto done; }
            const int w = cam.width(), h = cam.height(), np = w * h;
            for (int gi = 0; gi < 3; gi++) {
                int64_t q = 0, q0 = 0, last = 0, gap = 0;
                s.gain = gi == 0 ? 0 : gi == 1 ? 32 : 79;
                if (!expo[gi]) {  // the longest exposure that leaves the picture mid-grey
                    for (int e = cam.frameLines() / 2 - 1; e; e /= 2) {
                        s.exposure = 2 * (expo[gi] = e);
                        cam.setSettings(s);
                        const uint8_t *b = nullptr;
                        for (int i = 0; i < 6; i++) b = cam.takeFrame(&q, 1000);
                        double t = 0;
                        for (int i = 0; b && i < np; i++) t += b[i];
                        if (t / np < 120) break;
                    }
                }
                s.exposure = 2 * (expo[gi]);
                cam.setSettings(s);
                for (int i = 0; i < 10; i++) cam.takeFrame(&q, 1000);
                const uint64_t bad = cam.badFrames;
                std::vector<int> sum(np, 0), sq(np, 0);
                std::vector<uint8_t> first;
                int n = 0;
                double clipped = 0;
                for (; n < 48; n++) {
                    const uint8_t *b = cam.takeFrame(&q, 1000);
                    if (!b) break;
                    if (!n) first.assign(b, b + np), q0 = q; else gap = q - last > gap ? q - last : gap;
                    last = q;
                    for (int i = 0; i < np; i++) sum[i] += b[i], sq[i] += b[i] * b[i], clipped += b[i] >= 250;
                }
                if (n < 16) { printf("%d at %d fps %s: only %d frames came\n", m.w, m.fps, name, n); break; }
                std::vector<double> mean(np);
                double lvl = 0, var = 0;
                for (int i = 0; i < np; i++) mean[i] = (double)sum[i] / n, lvl += mean[i] / np, var += ((double)sq[i] / n - mean[i] * mean[i]) * n / (n - 1.0) / np;
                const double fps = (n - 1.0) * fq.QuadPart / (last - q0), ms = 1000.0 * gap / fq.QuadPart;
                const unsigned long long lost = cam.badFrames - bad;
                printf("%d %3d fps %-8s gain %2d exp %3d: %6.2f fps, %llu bad, gap %5.1f ms, level %6.2f, noise %5.2f, clipped %.2f %%\n",
                       w, m.fps, name, s.gain, s.exposure, fps, lost, ms, lvl, sqrt(var), 100 * clipped / np / n);
                fprintf(csv, "%d,%d,%s,%d,%d,%.3f,%llu,%.2f,%.3f,%.3f,%.3f\n", w, m.fps, name, s.gain, s.exposure, fps, lost, ms, lvl, sqrt(var), 100 * clipped / np / n);
                sprintf(path, "%s\\%d-%d-g%d-%s-mean16.pgm", dir, w, m.fps, s.gain, name);
                savePgm16(path, w, h, mean);
                sprintf(path, "%s\\%d-%d-g%d-%s-raw.pgm", dir, w, m.fps, s.gain, name);
                savePgm8(path, w, h, first.data());
            }
        }
    }
done:
    fclose(csv);
    ps3eye::Camera::testRegs.clear();
    ps3eye::Camera cam;  // opened once more: the sensor reset leaves none of the test values behind
    if (!devs.empty()) cam.open(devs[0]);
}

// Lens covered: the sensor's own black level calibration against held black (Camera::holdBlack). Per gain: each colour's mean level
// and how much it jumps from frame to frame (linear codes). dump: also saves raw frames at `gain` (PREFIX-own.raw, PREFIX-held.raw).
static void blackJitter(int fps, const char *dump, int gain, int exposure) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0, s.exposure = 508, s.gain = ps3eye::gainStep(63);
    cam.darkCapture = ps3eye::Camera::kBlackTarget;
    cam.setSettings(s);
    cam.start(640, fps);
    printf("COM13 %02x, COM14 %02x, 0x4D %02x\n", cam.testRead(0x3E), cam.testRead(0x3F), cam.testRead(0x4D));
    auto level = [&](double l[4]) {
        int64_t q;
        const uint8_t *b = cam.takeFrame(&q, 1000);
        std::fill(l, l + 4, 0.0);
        for (int i = 0; b && i < 640 * 480; i++) l[(i / 640 & 1) * 2 + (i & 1)] += ps3eye::Camera::linear(b[i]) / 64.0 / (640 * 120);
    };
    auto show = [&](const char *name, int frames) {
        double l[4], m[4] = {}, v[4] = {};
        std::vector<double> r, b;
        printf("%-28s first:", name);
        for (int i = 0; i < 6; i++) level(l), printf(" %.1f", l[0]);
        for (int i = 0; i < 6; i++) level(l);
        for (int i = 0; i < frames; i++) { level(l); for (int c = 0; c < 4; c++) m[c] += l[c] / frames, v[c] += l[c] * l[c] / frames; r.push_back(l[1]), b.push_back(l[2]), r.push_back((l[0] + l[3]) / 2); }
        printf(" | mean %.2f %.2f %.2f %.2f | jumps %.2f %.2f %.2f %.2f\n", m[0], m[1], m[2], m[3], sqrt(v[0] - m[0] * m[0]), sqrt(v[1] - m[1] * m[1]), sqrt(v[2] - m[2] * m[2]), sqrt(v[3] - m[3] * m[3]));
        const double g = (m[0] + m[3]) / 2;
        double er = 0, eb = 0;
        for (int i = 0; i < frames; i++) {
            const double k = r[i * 2 + 1] / g;
            er += pow(r[i * 2] - m[1] * k, 2) / frames, eb += pow(b[i] - m[2] * k, 2) / frames;
        }
        printf("  against green: red %.3f blue %.3f\n", sqrt(er), sqrt(eb));
    };
    auto regs = [&](const char *name) {
        printf("%s:", name);
        for (int r = 0x34; r <= 0x3F; r++) printf(" %02x=%02x", r, cam.testRead((uint8_t)r));
        printf(" 40=%02x 41=%02x\n", cam.testRead(0x40), cam.testRead(0x41));
    };
    show("as now", 40);
    cam.stop();
    // Per gain the two states right after each other, twice: light that changes does less harm. The jumps of red and blue against
    // green (scaled to its level) leave out what a lamp does to all colours.
    s.exposure = 2 * exposure;
    for (int g : {gain, 32, 16}) for (int k = 0; k < 4; k++) {
        const bool held = k & 1;
        cam.darkCapture = held ? 0 : 0x80;  // the usual target, but not held
        s.gain = ps3eye::gainStep(g), cam.setSettings(s), cam.start(640, fps);
        double l[4];
        for (int i = 0; i < 80; i++) level(l);
        char n[40];
        sprintf(n, "%s, gain %d", held ? "held" : "sensor's own", g), show(n, 40);
        if (FILE *f = g == gain && dump && k > 1 ? fopen((std::string(dump) + (held ? "-held.raw" : "-own.raw")).c_str(), "wb") : nullptr) {  // raw frames
            int64_t q;
            for (int i = 0; i < 64; i++) if (const uint8_t *b = cam.takeFrame(&q, 1000)) fwrite(b, 1, 640 * 480, f);
            fclose(f);
        }
        cam.stop();
    }
    cam.stop();
}

// Lens covered: mean raw frames (linear, raised black, float) for studying the pattern. Each file holds two means, of the odd
// and the even frames. Gains at 640x480 60 fps, then exposures at gain 63 in the modes apps are offered.
static void darkStudy(const char *dir) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    CreateDirectoryA(dir, nullptr);
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0;
    cam.darkCapture = ps3eye::Camera::kBlackCapture;
    std::vector<float> m[2];
    auto shot = [&](int g, int e, int frames) {
        s.gain = ps3eye::gainStep(g), s.exposure = 2 * e;
        cam.setSettings(s);
        const size_t np = (size_t)cam.width() * cam.height();
        int64_t q;
        for (int i = 0; i < 8; i++) cam.takeFrame(&q, 1000);
        int n[2] = {0, 0};
        for (auto &v : m) v.assign(np, 0);
        for (int i = 0; i < frames; i++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b) continue;
            for (size_t p = 0; p < np; p++) m[i & 1][p] += ps3eye::Camera::linear(b[p]) / 64.0f;
            n[i & 1]++;
        }
        char path[MAX_PATH];
        sprintf(path, "%s\\%d-%d-g%02d-e%03d.f32", dir, cam.width(), cam.fps(), g, e);
        FILE *f = fopen(path, "wb");
        for (int k = 0; k < 2; k++) {
            for (auto &v : m[k]) v /= (std::max)(1, n[k]);
            if (f) fwrite(m[k].data(), 4, np, f);
        }
        if (f) fclose(f);
        printf("%s: %d frames, %d lines\n", path, n[0] + n[1], cam.frameLines());
        fflush(stdout);
    };
    cam.setSettings(s);
    cam.start(640, 60);
    for (int g : {0, 8, 15, 16, 24, 31, 32, 40, 47, 48, 56, 63}) shot(g, 254, 120);
    for (auto [w, f] : {std::pair<int, int>{640, 75}, {640, 60}, {640, 50}, {640, 40}, {640, 30}, {320, 187}, {320, 150}, {320, 125}, {320, 100}, {320, 90}, {320, 75}, {320, 60}, {320, 30}}) {
        cam.setSettings(s);
        cam.start(w, f);
        const int top = cam.frameLines() / 2 - 1;
        for (int e : {top, top * 2 / 3, top / 3}) shot(63, e, 180);
    }
    cam.stop();
}

// Dark frame check, lens covered: the fixed pattern of 32-frame means with dark frame subtraction off and on,
// at gains 0, 16, 32, 63 and exposures 255 and 64; and each colour's black level with it on.
// warm > 0: instead, what is left at gain 63 (and 16) while the camera warms up, for that many seconds.
static void darkCheck(int width, int fps, int warm) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128;
    cam.setSettings(s);
    cam.start(width, fps);
    const int w = cam.width(), h = cam.height(), np = w * h;
    printf("%dx%d at %d fps: dark frames %s\n", w, h, cam.fps(), cam.darkActive() ? "loaded" : "NOT loaded");
    std::vector<double> m(np), sq(np);
    auto measure = [&](double &pat, double lvl[4]) {
        int64_t q;
        for (int i = 0; i < 80; i++) cam.takeFrame(&q, 1000);  // black is held after 64
        std::fill(m.begin(), m.end(), 0), std::fill(sq.begin(), sq.end(), 0);
        int n = 0;
        for (; n < 32; n++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b) break;
            for (int i = 0; i < np; i++) m[i] += b[i], sq[i] += (double)b[i] * b[i];
        }
        double noise = 0, sum = 0, ss = 0;
        int k = 0;
        for (int i = 0; i < np; i++) m[i] /= n, noise += (sq[i] / n - m[i] * m[i]) * n / (n - 1.0);
        noise /= (double)np * n;
        for (int y = 0; y < h; y += 2) for (int x = 0; x < w; x += 2) { double v = m[(size_t)y * w + x]; sum += v, ss += v * v, k++; }
        pat = sqrt(fmax(0, ss / k - (sum / k) * (sum / k) - noise));
        for (int c = 0; c < 4; c++) {
            double t = 0; int j = 0;
            for (int y = c / 2; y < h; y += 2) for (int x = c % 2; x < w; x += 2) t += m[(size_t)y * w + x], j++;
            lvl[c] = t / j;
        }
    };
    for (const uint64_t t0 = GetTickCount64(); warm && GetTickCount64() - t0 < warm * 1000ull;) {
        s.exposure = 2 * (cam.frameLines() / 2 - 1), s.darkFrame = 1;
        printf("  %4.0f s", (GetTickCount64() - t0) / 1000.0);
        for (int g : {63, 16}) {
            double p1, l1[4];
            s.gain = ps3eye::gainStep(g), cam.setSettings(s), measure(p1, l1);
            printf("  gain %d: pattern %.2f, black %.2f %.2f %.2f %.2f", g, p1, l1[0], l1[1], l1[2], l1[3]);
        }
        printf("\n"), fflush(stdout), Sleep(10000);
    }
    if (!warm) for (int e : {cam.frameLines() / 2 - 1, cam.frameLines() / 4, 64})
        for (int g : {0, 16, 32, 63}) {
            double p0, p1, l0[4], l1[4];
            s.exposure = 2 * e, s.gain = ps3eye::gainStep(g), s.darkFrame = 0;
            cam.setSettings(s);
            measure(p0, l0);
            s.darkFrame = 1;
            cam.setSettings(s);
            measure(p1, l1);
            printf("  exposure %3d gain %2d: pattern %5.2f -> %5.2f codes; black G R B G %.1f %.1f %.1f %.1f -> %.1f %.1f %.1f %.1f\n",
                   e, g, p0, p1, l0[0], l0[1], l0[2], l0[3], l1[0], l1[1], l1[2], l1[3]);
        }
    cam.stop();
}

// The same with the blue boost, lens covered: warm light's white balance (red 59, green 129) with blue 255 (no boost), 256
// (boost, register 147) and 443 (boost, register 255). For red, blue and one green: the fixed pattern before -> after, the
// correction's strength (1.00: right, below 1: it takes away too much), and the black level.
static void darkBoostCheck(int width, int fps) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbAuto;
    cam.setSettings(s);
    cam.start(width, fps);
    const int w = cam.width(), h = cam.height(), np = w * h, N = 32;
    printf("%dx%d at %d fps: dark frames %s\n", w, h, cam.fps(), cam.darkActive() ? "loaded" : "NOT loaded");
    struct Mean { std::vector<double> m, var; };  // per pixel: mean, and the mean's own noise
    auto capture = [&](Mean &r) {
        int64_t q;
        for (int i = 0; i < 80; i++) cam.takeFrame(&q, 1000);  // black is held after 64
        r.m.assign(np, 0), r.var.assign(np, 0);
        for (int n = 0; n < N; n++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            for (int i = 0; b && i < np; i++) r.m[i] += b[i], r.var[i] += (double)b[i] * b[i];
        }
        for (int i = 0; i < np; i++) r.m[i] /= N, r.var[i] = (r.var[i] / N - r.m[i] * r.m[i]) / (N - 1);
    };
    ps3eye::Camera::AutoValues v;
    v.lines = 254, v.gain = 0, v.red = 59, v.green = 129;
    for (int blue : {255, 256, 443})
        for (int g : {0, 16, 32, 48, 63}) {
            Mean a, b;
            v.blue = blue;
            s.exposure = 2 * (cam.frameLines() / 2 - 1), s.gain = ps3eye::gainStep(g), s.darkFrame = 0;
            cam.setSettings(s);
            cam.setAuto(v);
            capture(a);
            s.darkFrame = 1;
            cam.setSettings(s);
            capture(b);
            printf("  blue %d gain %2d:", blue, g);
            for (int c : {1, 2, 0}) {
                double ma = 0, mb = 0, k = np / 4.0, saa = 0, sbb = 0, sab = 0, na = 0, nb = 0;
                auto each = [&](auto f) { for (int y = c / 2; y < h; y += 2) for (int x = c % 2; x < w; x += 2) f((size_t)y * w + x); };
                each([&](size_t i) { ma += a.m[i] / k, mb += b.m[i] / k, na += a.var[i] / k, nb += b.var[i] / k; });
                each([&](size_t i) { double x = a.m[i] - ma, y = b.m[i] - mb; saa += x * x / k, sbb += y * y / k, sab += x * y / k; });
                const double offs = saa + sbb - 2 * sab - na - nb, on = saa - sab - na;  // the subtracted pattern; how much of it was there
                printf("  %s %5.2f -> %4.2f x%.2f black %4.1f -> %4.1f", c == 1 ? "red" : c == 2 ? "blue" : "green", sqrt(fmax(0, saa - na)),
                       sqrt(fmax(0, sbb - nb)), offs > 0.05 ? on / offs : 0, ma, mb);
            }
            printf("\n");
        }
    cam.stop();
}

// `liftcheck W FPS [LINES [0]]`: the same brightness from the sensor's gain and from 4x plus the digital lift, in turn, with the
// noise filter on (0: off and longer means, for the pattern alone). Per way: each colour's mean, what stays the same over the frames (pattern), what changes (noise), and
// how much of the picture is white. Lens covered: what is left in the dark. A still scene: highlights.
static void liftCheck(int w, int fps, int lines, bool filter) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbAuto, s.denoise = filter, s.denoiseStrength = 100, s.shading = 0;
    cam.setSettings(s);
    cam.start(w, fps);
    const int h = cam.height(), n = w * h;
    printf("%dx%d at %d fps, %d lines: dark frames %s\n", w, h, cam.fps(), lines, cam.darkActive() ? "loaded" : "NOT loaded");
    std::vector<uint8_t> out(n * 3), last(n * 3);
    std::vector<float> mean(n * 3);
    for (int round = 0; round < (filter ? 2 : 1); round++)
        for (int k = 0; k < 4; k++) {
            ps3eye::Processor p;  // a new noise filter each time
            p.configure(w, h), p.set(s);
            ps3eye::Camera::AutoValues v;
            v.lines = lines ? lines : cam.frameLines() - 2, v.red = 90, v.green = 110, v.blue = 255;
            const int step[] = {0x7F, 0x30, 0xFF, 0x30};
            const float lift[] = {1, 15.5f / 4, 1, 7.75f};
            v.gain = step[k], v.lift = lift[k];
            cam.setAuto(v);
            int64_t q;
            for (int i = 0; i < 90; i++) cam.takeFrame(&q, 1000);  // black is held after 64
            std::fill(mean.begin(), mean.end(), 0.0f);
            double change = 0;
            long white = 0;
            int got = 0;
            for (int i = 0; i < (filter ? 60 : 400); i++) {
                const uint8_t *b = cam.takeFrame(&q, 1000);
                if (!b) { printf("no frame\n"); return; }
                follow(p, cam.live());
                p.process(b, Format::RGB24, out.data(), false);
                if (i < 28) { last = out; continue; }
                got++;
                for (int j = 0; j < n * 3; j++) mean[j] += out[j], change += (out[j] - last[j]) * (out[j] - last[j]) / 2.0, white += out[j] >= 253;
                last = out;
            }
            double m[3] = {}, sq = 0;
            for (int j = 0; j < n * 3; j++) mean[j] /= got, m[j % 3] += mean[j] / n;
            for (int y = 0; y < h; y++)  // against the mean of 8 pixels to either side: slow changes are the scene's or the lens's
                for (int x = 8; x < w - 8; x++) {
                    double a = 0;
                    for (int d = -8; d <= 8; d++) a += mean[(y * w + x + d) * 3 + 1] / 17;
                    sq += (mean[(y * w + x) * 3 + 1] - a) * (mean[(y * w + x) * 3 + 1] - a);
                }
            double ph[4] = {};  // green by place in the 2 x 2 colour cell: differences make a fine grid
            for (int j = 0; j < n; j++) ph[(j / w & 1) * 2 + (j % w & 1)] += mean[j * 3 + 1] * 4 / n;
            printf("  %-22s R %5.1f G %5.1f B %5.1f, grid %.1f %.1f %.1f %.1f, pattern %.2f, noise %.2f, white %.2f %%\n", k == 0 ? "sensor 15.5x" : k == 1 ? "sensor 4x, lift 3.9x" : k == 2 ? "sensor 31x" : "sensor 4x + lift 7.75x", m[2], m[1], m[0], ph[0] - m[1], ph[1] - m[1], ph[2] - m[1], ph[3] - m[1],
                   sqrt(sq / (h * (w - 16))), sqrt(change / got / (n * 3)), white * 100.0 / got / (n * 3));
            fflush(stdout);
        }
    cam.stop();
}

// Switches the blue boost on and off while streaming, at the same white balance: does one frame flash? Prints blue / green
// around each switch, and the largest step against the frames before. Fixed exposure; keep the scene still.
static void boostTest(int w, int fps) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 1, s.antiFlicker = ps3eye::kFlicker50, s.whiteBalance = ps3eye::kWbAuto, s.darkFrame = 1;
    cam.setSettings(s);
    cam.start(w, fps);
    ps3eye::Camera::AutoValues v;
    v.lines = 254, v.gain = 0x10, v.red = 60, v.green = 90;
    double worst = 0;
    for (int n = 0; n < 12; n++) {
        const bool on = n & 1;
        v.blue = on ? 256 : 229;  // a 12 % step by itself
        cam.setAuto(v);
        int64_t q;
        double r[10] = {};
        for (double &x : r) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b) { printf("no frame\n"); return; }
            double g = 0, bl = 0;
            for (int y = 0; y < cam.height(); y += 2)
                for (int i = 0; i < w; i += 2) g += b[y * w + i], bl += b[(y + 1) * w + i];
            x = bl / g;
        }
        if (n == 0) continue;
        double lo = (std::min)(r[0], r[9]), hi = (std::max)(r[0], r[9]);
        printf("%s:", on ? "on " : "off");
        for (double x : r) printf(" %.3f", x), worst = (std::max)(worst, (std::max)(lo - x, x - hi) / lo);
        printf("\n");
    }
    printf("largest overshoot %.1f %%\n", worst * 100);
}

// Flicker frames: raw frames under the room's lights at several exposures, anti-flicker off, for offline tests of
// banding and its removal. 640x480 at the given rate, gain 16, manual white balance 128; 32 frames per exposure in
// DIR\eE\frame-NN.pgm. Prints each exposure's mean level.
static void flickerFrames(const char *dir, int fps, int gain) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual, s.gain = ps3eye::gainStep(gain);
    s.red = s.green = s.blue = 128, s.darkFrame = 1;
    cam.setSettings(s);
    cam.start(640, fps);
    CreateDirectoryA(dir, nullptr);
    for (int e : {16, 50, 100, 153, 200, 255}) {
        s.exposure = 2 * e;
        cam.setSettings(s);
        int64_t q;
        for (int i = 0; i < 6; i++) cam.takeFrame(&q, 1000);
        char sub[MAX_PATH];
        sprintf_s(sub, "%s\\e%d", dir, e);
        CreateDirectoryA(sub, nullptr);
        double sum = 0;
        int n = 0;
        for (; n < 32; n++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            if (!b) break;
            char path[MAX_PATH];
            sprintf_s(path, "%s\\frame-%02d.pgm", sub, n);
            savePgm8(path, 640, 480, b);
            for (int i = 0; i < 640 * 480; i += 97) sum += b[i];
        }
        printf("exposure %3d (%.1f ms): %d frames, mean %.1f\n", e, e * 2.0 / (cam.frameLines() * cam.fps()) * 1000, n, sum / (n * (640 * 480 / 97 + 1)));
    }
    cam.stop();
}

// Live band check under the room's lights: 640x480 at 60 fps, gain 63, each exposure with band removal off and on;
// bands left = rms over 48 frames of the sine (at the light period) in each output frame's green row means against
// their mean over the frames (rolling bands show, the scene cancels).
static void bandLive(int fps, int width, bool user) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlicker50, s.whiteBalance = ps3eye::kWbManual, s.gain = ps3eye::gainStep(63);
    s.red = s.green = s.blue = 128, s.denoise = 0;
    if (user) s = ps3eye::loadSettings(ps3eye::cameraOn(ps3eye::cameraId(devs[0])));  // the user's saved settings, as they are
    cam.setSettings(s);
    cam.start(width, fps);
    const int W = cam.width(), H = cam.height();
    const double P = ps3eye::AutoControl::bandPeriod(s, W, cam.fps());
    printf("%dx%d at %d fps, light period %.1f rows\n", W, H, cam.fps(), P);
    if (P <= 0) return;
    std::vector<uint8_t> out(W * H * 3);
    const int full = 255, cyc = (int)lround(fmin(P, cam.frameLines() - 2) / 2);  // whole frame, one light cycle
    std::vector<int> exps = {cyc * 2 / 3, cyc, full};
    if (user && s.autoExposure) {  // let our auto exposure settle for 4 s, then hold what it chose for both runs
        ps3eye::AutoControl ac;
        int64_t q;
        for (int n = 0; n < cam.fps() * 4; n++) {
            const uint8_t *f = cam.takeFrame(&q, 1000);
            if (f) ac.frame(f, W, H, cam.fps(), cam, s);
        }
        s.autoExposure = 0, s.exposure = ac.sent().lines, s.gain = cam.live().gain, s.lift = (int)lround(cam.live().lift * 100);  // in the sliders' terms
        printf("  auto exposure chose %d lines, gain %d\n", ac.sent().lines, s.gain);
    }
    if (user) exps = {s.exposure / 2};
    for (int e : exps)
        for (int on : {0, 1}) {
            s.exposure = 2 * e;
            cam.setSettings(s);
            ps3eye::Processor proc;
            proc.configure(W, H);
            proc.set(s);
            proc.setLight(on ? P : 0, cam.frameLines());
            std::vector<std::vector<double>> prof;
            int64_t q;
            for (int n = 0; n < 78; n++) {  // 30 frames to settle (exposure, estimate), then 48 measured
                const uint8_t *b = cam.takeFrame(&q, 1000);
                if (!b) continue;
                proc.setExposure(cam.live().lines, cam.live().turn, cam.live().light, cam.live().own, cam.live().redTimes, cam.live().blueTimes, cam.live().asked());
                proc.process(b, ps3eye::Format::RGB24, out.data(), false);
                if (n < 30) continue;
                std::vector<double> r(H);
                for (int y = 0; y < H; y++) {
                    double a = 0;
                    for (int x = 0; x < W; x++) a += out[(y * W + x) * 3 + 1];
                    r[y] = a / W;
                }
                prof.push_back(r);
            }
            std::vector<double> mean(H, 0);
            for (auto &r : prof) for (int y = 0; y < H; y++) mean[y] += r[y] / prof.size();
            double ss = 0;
            for (auto &r : prof) {
                // least squares of constant + cos + sin: with 1.5 cycles in a frame a plain projection would count the
                // black level's frame-to-frame jumps as bands
                double M[3][4] = {};
                for (int y = 4; y < H - 4; y++) {
                    const double v = mean[y] > 2 ? r[y] / mean[y] - 1 : 0, t = 2 * 3.14159265358979 * y / P;
                    const double a[3] = {1, cos(t), sin(t)};
                    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) M[i][j] += a[i] * a[j]; M[i][3] += a[i] * v; }
                }
                for (int i = 0; i < 3; i++)
                    for (int j = i + 1; j < 3; j++) { const double f = M[j][i] / M[i][i]; for (int k = i; k < 4; k++) M[j][k] -= f * M[i][k]; }
                const double x2 = M[2][3] / M[2][2], x1 = (M[1][3] - M[1][2] * x2) / M[1][1];
                const double a = hypot(x1, x2);
                ss += a * a;
            }
            printf("  exposure %.1f ms, removal %s: bands %.1f %%%s\n", e * 2.0 / (cam.frameLines() * cam.fps()) * 1000, on ? "on " : "off",
                   100 * sqrt(ss / prof.size()), on ? "" : "");
            if (on) printf("    (light measured at %.1f %%)\n", proc.lamps().amplitude() * 100);
        }
    cam.stop();
}

// Automatic exposure check: 4 s of our auto exposure (anti-flicker by region) at width x fps, with flickerSoft off
// and on; prints the exposure (lines, ms) and gain the camera ends at.
static void aeTest(int width, int fps) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return; }
    for (int soft : {0, 1, 2}) {  // 2: anti-flicker off
        Plain s;
        s.autoExposure = 1, s.antiFlicker = soft == 2 ? ps3eye::kFlickerOff : ps3eye::kFlickerAuto, s.flickerSoft = soft, s.whiteBalance = ps3eye::kWbManual;
        s.red = s.green = s.blue = 128;
        cam.setSettings(s);
        cam.start(width, fps);
        ps3eye::AutoControl ac;
        int64_t q;
        int changes = 0;
        ps3eye::RawStats st = {};
        for (int n = 0; n < cam.fps() * 6; n++) {
            const uint8_t *b = cam.takeFrame(&q, 1000);
            const int was = ac.sent().lines;
            if (b) ac.frame(b, cam.width(), cam.height(), cam.fps(), cam, s), st = ps3eye::rawStats(b, cam.width(), cam.height());
            changes += n > cam.fps() * 4 && was != ac.sent().lines;
        }
        auto l = cam.live();
        const int lines = ac.sent().lines, g = ac.sent().gain;
        const double mult = (1 << (g >> 4 == 0 ? 0 : g >> 4 == 1 ? 1 : g >> 4 == 3 ? 2 : g >> 4 == 7 ? 3 : 4)) * (1 + (g & 15) / 16.0);
        printf("%dx%d at %d fps, flickerSoft %d: exposure %d lines = %.1f ms of %.1f, gain x%.2f (live %d/%d)\n", cam.width(), cam.height(), cam.fps(), soft,
               lines, lines * 1000.0 / (cam.frameLines() * cam.fps()), 1000.0 / cam.fps(), mult, l.exposure, l.gain);
        printf("    raw picture: mean %.0f, brightest %d (of 255), %.2f %% blown out; exposure changed %d times in the last 2 s\n", st.y, st.top, 100 * st.clipped, changes);
        cam.stop();
    }
}

// Going over from automatic to manual, as the settings panel does it: the live values through the sliders' whole numbers and
// ranges. The picture must not change. Automatic settles for 2 s; then 20 frames before and 20 after, compared in 16 x 12
// areas, three times: exposure alone, white balance alone, both. Prints numbers only.
static bool handOver(int width, int fps) {
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return false; }
    bool good = true;
    for (int what = 1; what <= 3; what++) {
        Plain s;
        s.antiFlicker = ps3eye::kFlicker50, s.shading = 0;
        cam.setSettings(s);
        if (!cam.start(width, fps)) return false;
        const int W = cam.width(), H = cam.height(), N = 16 * 12;
        ps3eye::Processor proc;
        proc.configure(W, H), proc.set(s), proc.setLight(ps3eye::AutoControl::bandPeriod(s, W, fps), cam.frameLines());
        ps3eye::AutoControl ac;
        std::vector<uint8_t> out(W * H * 3);
        std::vector<double> sum[2];
        const int settle = fps * 2, mean = (std::max)(20, fps / 5);
        ps3eye::Camera::Live a = {}, b = {};
        for (int part = 0; part < 2; part++) {
            sum[part].assign(N * 3, 0);
            for (int n = 0; n < (part ? 12 : settle) + mean; n++) {
                int64_t q;
                const uint8_t *f = cam.takeFrame(&q, 1000);
                if (!f) return false;
                if (part || n < settle) ac.frame(f, W, H, fps, cam, s);
                follow(proc, cam.live());
                proc.process(f, ps3eye::Format::RGB24, out.data(), false);
                if (n < (part ? 12 : settle)) continue;
                for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 3; c++)
                    sum[part][((y * 12 / H) * 16 + x * 16 / W) * 3 + c] += out[(y * W + x) * 3 + c] / (double)mean / (W / 16) / (H / 12);
            }
            (part ? b : a) = cam.live();
            if (part) break;
            const ps3eye::Camera::Live l = cam.live();
            if (what & 1) s.autoExposure = 0, s.exposure = l.exposure, s.gain = l.gain, s.lift = (int)lround(l.lift * 100);
            if (what & 2) s.whiteBalance = ps3eye::kWbManual, s.red = l.red, s.green = l.green, s.blue = l.blue;
            for (int i = 0; i < ps3eye::kNumFields; i++) {
                const ps3eye::Field &k = ps3eye::kFields[i];
                if (s.*k.p < k.min || s.*k.p > k.max) printf("  %ls: %d is outside the slider\n", k.name, s.*k.p), good = false;
            }
            cam.setSettings(s);
        }
        double rgb[3] = {}, worst = 0;
        for (int i = 0; i < N * 3; i++) {
            const double d = sum[1][i] - sum[0][i];
            rgb[i % 3] += d / N, worst = (std::max)(worst, fabs(d));
        }
        const bool same = (!(what & 1) || (a.exposure == b.exposure && a.gain == b.gain && a.lift == b.lift)) &&
                          (!(what & 2) || (a.red == b.red && a.green == b.green && a.blue == b.blue));
        printf("%dx%d %d fps, %s to manual: exposure %d gain %.2fx digital %.2fx wb %d/%d/%d; picture changed by %+.2f %+.2f %+.2f (R G B, of 255), worst area %.1f%s\n", W, H, fps,
               what == 1 ? "exposure" : what == 2 ? "white balance" : "both", b.exposure, ps3eye::gainOf(b.gain), (double)b.lift, b.red, b.green, b.blue, rgb[2], rgb[1], rgb[0], worst,
               same ? "" : "  VALUES DIFFER");
        good = good && same;
        cam.stop();
    }
    return good;
}

// Scene survey: a still scene (nothing moving, light unchanged). For each mode, exposure and gain, 16 raw
// frames: the mean level above black, the temporal noise per pixel and their ratio (signal to noise; higher is
// cleaner), and the clipped share. Settings with the same brightness can then be compared: long exposure and low
// gain against short exposure and high gain. Writes scene.csv and prints the cleanest settings that are neither
// too dark nor clipped.
static void sceneSurvey(const char *dir) {
    CreateDirectoryA(dir, nullptr);
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use (error %lu)\n", GetLastError()); return; }
    char path[MAX_PATH];
    sprintf(path, "%s\\raw", dir);
    CreateDirectoryA(path, nullptr);
    writeRawReadme(dir, "a still scene in a dim room; 8 frames per setting for exposure 255/64/16 and gain 0/16/63; dark frame subtraction off (frames as the sensor sends them)");
    sprintf(path, "%s\\scene.csv", dir);
    FILE *csv = fopen(path, "w");
    if (!csv) { printf("cannot write %s\n", path); return; }
    fprintf(csv, "width,fps,exposure,gain,exposure_ms,frames,mean_above_black,temporal_sd,snr,clipped\n");
    struct Row { int w, fps, e, g; double ms, mean, sd, snr, clip; };
    std::vector<Row> rows;
    const std::pair<int, int> modes[] = {{640, 75}, {640, 60}, {640, 30}, {640, 15}, {320, 187}, {320, 60}, {320, 30}};
    Plain s;
    s.autoExposure = 0, s.antiFlicker = ps3eye::kFlickerOff, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0;  // untouched raw, for the noise research
    for (auto [mw, mf] : modes) {
        s.exposure = 510, s.gain = 0;
        cam.setSettings(s);
        if (!cam.start(mw, mf)) continue;
        const int w = cam.width(), h = cam.height(), np = w * h, lines = cam.frameLines();
        std::vector<double> sum(np), sq(np);
        for (int e : {255, 128, 64, 32, 16})
            for (int g : {0, 8, 16, 24, 32, 48, 63}) {
                s.exposure = 2 * e, s.gain = ps3eye::gainStep(g);
                cam.setSettings(s);
                int64_t q;
                for (int i = 0; i < 4; i++) cam.takeFrame(&q, 1000);
                std::fill(sum.begin(), sum.end(), 0), std::fill(sq.begin(), sq.end(), 0);
                int got = 0;
                long clipped = 0;
                const bool keep = (e == 255 || e == 64 || e == 16) && (g == 0 || g == 16 || g == 63);  // raw frames saved
                char sub[MAX_PATH];
                sprintf(sub, "%s\\raw\\%dx%d-%dfps-e%d-g%d", dir, w, h, cam.fps(), e, g);
                if (keep) CreateDirectoryA(sub, nullptr);
                for (int f = 0; f < 16; f++) {
                    const uint8_t *b = cam.takeFrame(&q, 1000);
                    if (!b) break;
                    if (keep && got < 8) {
                        sprintf(path, "%s\\frame-%02d.pgm", sub, got);
                        savePgm8(path, w, h, b);
                    }
                    got++;
                    for (int i = 0; i < np; i++) sum[i] += b[i], sq[i] += (double)b[i] * b[i], clipped += b[i] >= 250;
                }
                if (got < 4) continue;
                double m = 0, v = 0;
                for (int i = 0; i < np; i++) {
                    double mm = sum[i] / got;
                    m += mm / np, v += fmax(0, sq[i] / got - mm * mm) * got / (got - 1.0) / np;
                }
                Row r = {w, cam.fps(), e, g, fmin(2.0 * e, lines - 2.0) / ((double)cam.fps() * lines) * 1000, m - ps3eye::kBlack, sqrt(v), 0, (double)clipped / got / np};
                r.snr = r.sd > 0 ? r.mean / r.sd : 0;
                rows.push_back(r);
                fprintf(csv, "%d,%d,%d,%d,%.2f,%d,%.2f,%.3f,%.2f,%.4f\n", r.w, r.fps, e, g, r.ms, got, r.mean, r.sd, r.snr, r.clip);
                fflush(csv);
                printf("%3d %3d fps exp %3d (%5.1f ms) gain %2d: level %6.1f, noise %5.2f, signal/noise %5.1f, clipped %.2f %%\n",
                       r.w, r.fps, e, r.ms, g, r.mean, r.sd, r.snr, 100 * r.clip);
            }
        cam.stop();
    }
    fclose(csv);
    std::vector<Row> ok;
    for (const Row &r : rows) if (r.mean >= 30 && r.clip < 0.01) ok.push_back(r);
    std::sort(ok.begin(), ok.end(), [](const Row &a, const Row &b) { return a.snr > b.snr; });
    printf("\ncleanest settings (level at least 30, under 1 %% clipped):\n");
    for (size_t i = 0; i < ok.size() && i < 10; i++)
        printf("  %d at %d fps, exposure %d (%.1f ms), gain %d: signal/noise %.1f, level %.0f\n", ok[i].w, ok[i].fps, ok[i].e, ok[i].ms, ok[i].g, ok[i].snr, ok[i].mean);
    printf("wrote %s\\scene.csv\n", dir);
}

// Ghosting bench: a still noisy background (Gaussian noise, new each frame) and a moving object, as a face or
// hand in front of a wall. Measures the trail (mean signed error where the object was 1-4 frames ago: a ghost
// leans towards the object), the noise left inside the moving object, and on the still background.
struct GhostCase { const char *name; int ow, oh, contrast, speed; double sigma; int texture; double lift = 1; };  // lifted: a dark scene
// behind: errors where the object left 1-4, 5-12 and 13-30 frames ago (there the picture should be calm again).
static double ghostRun(const GhostCase &c, int strength, double &trailOut, double &movingOut, double &stillOut, double *behind = nullptr, bool adapts = false) {
    const int W = 320, H = 240;
    std::vector<uint8_t> b(W * H), o(W * H * 3);
    std::vector<int> truth(W * H), lastCovered(W * H, -100);
    ps3eye::Processor pd;
    pd.configure(W, H);
    Plain sd;
    sd.denoise = strength > 0, sd.denoiseStrength = strength > 0 ? strength : 50, sd.denoiseAuto = adapts, sd.demosaic = 0;
    pd.set(sd), pd.setLift(c.lift);
    uint8_t lifted[4096];
    ps3eye::Processor::liftCurve(c.lift, lifted);
    unsigned rs = 1;
    auto gauss = [&]() {  // Box-Muller from an LCG
        rs = rs * 1664525 + 1013904223; double u1 = ((rs >> 8) + 1) / 16777217.0;
        rs = rs * 1664525 + 1013904223; double u2 = (rs >> 8) / 16777216.0;
        return sqrt(-2 * log(u1)) * cos(6.283185307 * u2);
    };
    double trail = 0, inside = 0, still = 0;
    long nt = 0, ni = 0, ns = 0, nb[3] = {};
    double sb[3] = {};
    const int range = W - c.ow;
    for (int f = 0; f < 90; f++) {
        int t = (f * c.speed) % (2 * range), ox = t < range ? t : 2 * range - t, oy = (H - c.oh) / 2;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bool in = x >= ox && x < ox + c.ow && y >= oy && y < oy + c.oh;
                int v = (c.lift > 1 ? 45 : 90) + (x * (c.lift > 1 ? 25 : 40)) / W + (in ? c.contrast + (int)lround(c.texture * sin((x - ox) * 0.21) * cos((y - oy) * 0.17)) : 0);
                truth[y * W + x] = c.lift > 1 ? lifted[v * 16] : v;
                if (in) lastCovered[y * W + x] = f;
                int n = (int)lround(v + c.sigma * gauss());
                b[y * W + x] = (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
            }
        pd.process(b.data(), Format::RGB24, o.data(), false);
        if (f < 30) continue;
        for (int y = 4; y < H - 4; y++)
            for (int x = 4; x < W - 4; x++) {
                int i = y * W + x, age = f - lastCovered[i];
                double e = o[i * 3 + 1] - truth[i];
                if (age == 0) {
                    if (x >= ox + 4 && x < ox + c.ow - 4 && y >= oy + 4 && y < oy + c.oh - 4) inside += e * e, ni++;
                } else if (age >= 1 && age <= 4) trail += e, nt++;
                else if (lastCovered[i] < 0) still += e * e, ns++;
                if (age >= 1 && age <= 30) { const int k = age <= 4 ? 0 : age <= 12 ? 1 : 2; sb[k] += e * e, nb[k]++; }
            }
    }
    for (int k = 0; k < 3; k++) if (behind) behind[k] = nb[k] ? sqrt(sb[k] / nb[k]) : 0;
    trailOut = nt ? trail / nt : 0, movingOut = ni ? sqrt(inside / ni) : 0, stillOut = ns ? sqrt(still / ns) : 0;
    return pd.stacked();
}

static void ghostBench() {
    const GhostCase cases[] = {{"small object, faint", 60, 60, 20, 6, 4, 0}, {"big object", 160, 200, 25, 10, 4, 0},
                               {"big textured object", 160, 200, 25, 10, 4, 12}, {"big textured object, fast", 160, 200, 25, 24, 4, 12},
                               {"big object, high gain", 160, 200, 30, 10, 8, 0}, {"big textured, high gain", 160, 200, 30, 16, 8, 12},
                               {"big object, high gain, faint", 160, 200, 12, 6, 8, 0}, {"small, high gain, very faint", 60, 60, 8, 3, 8, 0},
                               {"dark, big textured object", 160, 200, 20, 8, 7, 8, 7.75}, {"dark, small and faint", 60, 60, 6, 3, 7, 0, 7.75},
                               {"bright, big textured object", 160, 200, 25, 10, 1.5, 12}, {"bright, small and faint", 60, 60, 3, 3, 1.5, 0}};
    std::vector<std::string> out(std::size(cases) * 4);
    std::vector<std::thread> jobs;
    std::atomic<size_t> next{0};
    for (int j = 0; j < 5; j++) jobs.emplace_back([&] {
        for (size_t i; (i = next++) < out.size();) {
            const GhostCase &c = cases[i / 4];
            const int strength = i % 2 ? 100 : 50;
            const bool adapts = i % 4 > 1;
            double t, m, s, b[3];
            char line[256];
            const double frames = ghostRun(c, strength, t, m, s, b, adapts);
            sprintf(line, "%-29s noise %.0f, strength %3d %s %5.1f frames: trail %+5.2f; errors: moving %4.2f, still %4.2f, left 1-4 frames ago %4.2f, 5-12 %4.2f, 13-30 %4.2f\n", c.name, c.sigma, strength, adapts ? "auto  " : "manual", frames, t, m, s, b[0], b[1], b[2]);
            out[i] = line;
        }
    });
    for (auto &j : jobs) j.join();
    for (auto &l : out) printf("%s", l.c_str());
}

// Motion clip for denoiser comparisons: our auto exposure settles for 3 s (anti-flicker by region), then exposure,
// gain and white balance (neutral 128) are held and SECONDS of untouched raw frames are recorded: no dark frame
// subtraction, no processing. Beeps mark the phases for the person moving the object: (low beep) background only, then
// (beep) slow horizontal pass, (beep) slow vertical pass, (beep) fast passes, (two beeps) done. Logs when each
// batch of rows became readable (the API the filter uses for row-by-row processing) and every frame's id, so gaps
// show frames the camera started that never completed or that the recorder missed.
static void recordMotion(const char *dir, int width, int fps, double seconds) {
    CreateDirectoryA(dir, nullptr);
    auto devs = testDevices();
    ps3eye::Camera cam;
    if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use (error %lu)\n", GetLastError()); return; }
    Plain s;
    s.autoExposure = 1, s.antiFlicker = ps3eye::kFlickerAuto, s.flickerSoft = 1, s.whiteBalance = ps3eye::kWbManual;
    s.red = s.green = s.blue = 128, s.darkFrame = 0, s.denoise = 0;
    cam.setSettings(s);
    if (!cam.start(width, fps)) { printf("cannot start %d at %d fps\n", width, fps); return; }
    const int W = cam.width(), H = cam.height(), F = cam.fps();
    {
        ps3eye::AutoControl ac;
        int64_t q;
        for (int n = 0; n < F * 3; n++) {
            if (n % F == 0) Beep(1200, 40);  // countdown ticks while exposure settles: get out of view
            const uint8_t *f = cam.takeFrame(&q, 1000);
            if (f) ac.frame(f, W, H, F, cam, s);
        }
        s.autoExposure = 0, s.exposure = ac.sent().lines, s.gain = cam.live().gain, s.lift = (int)lround(cam.live().lift * 100);
        cam.setSettings(s);
        for (int n = 0; n < 4; n++) cam.takeFrame(&q, 1000);  // let the held values reach the frames
    }
    const double expMs = s.exposure * 1.0 / (cam.frameLines() * F) * 1000;
    printf("%dx%d at %d fps: exposure %d (%.2f ms), gain %d, white balance 128/128/128; recording %.0f s\n", W, H, F, s.exposure, expMs, s.gain, seconds);
    LARGE_INTEGER fq, t0, t;
    QueryPerformanceFrequency(&fq);
    auto us = [&](int64_t q) { return (q - t0.QuadPart) * 1e6 / fq.QuadPart; };
    const double phases[] = {3, 8, 13, seconds};  // background | slow horizontal | slow vertical | fast | end
    HANDLE beeper = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        const double *ph = (const double *)p;
        const DWORD start = GetTickCount();
        Beep(440, 300);  // recording: keep out of view
        for (int i = 0; i < 4; i++) {
            while (GetTickCount() - start < ph[i] * 1000) Sleep(5);
            Beep(i == 3 ? 660 : 880, 150);
            if (i == 3) Beep(660, 150);
        }
        return 0;
    }, (LPVOID)phases, 0, nullptr);
    QueryPerformanceCounter(&t0);
    std::vector<std::vector<uint8_t>> frames;
    struct Info { uint64_t id; double doneUs; int phase; };
    std::vector<Info> info;
    struct Batch { size_t frame; uint64_t id; int rows; double us; };
    std::vector<Batch> batches;
    std::vector<uint64_t> dropped;
    const uint64_t bad0 = cam.badFrames;
    while (true) {
        QueryPerformanceCounter(&t);
        const double el = us(t.QuadPart) / 1e6;
        if (el >= seconds) break;
        uint64_t id;
        const uint8_t *b = cam.beginFrame(&id, 1000);
        if (!b) { printf("no frame for 1 s\n"); break; }
        int r = 0;
        int64_t q = 0;
        while (r < H && (r = cam.waitRows(id, r + 1, &q, 500)) >= 0) {
            QueryPerformanceCounter(&t);
            batches.push_back({frames.size(), id, r, us(t.QuadPart)});
        }
        if (r != H) { dropped.push_back(id); continue; }
        int ph = 0;
        while (ph < 3 && el >= phases[ph]) ph++;
        frames.emplace_back(b, b + (size_t)W * H);
        info.push_back({id, us(q), ph});
    }
    cam.stop();
    WaitForSingleObject(beeper, 3000);
    CloseHandle(beeper);
    const uint64_t bad = cam.badFrames - bad0;

    char path[MAX_PATH];
    sprintf(path, "%s\\frames.raw", dir);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); return; }
    for (auto &fr : frames) fwrite(fr.data(), 1, fr.size(), f);
    fclose(f);
    sprintf(path, "%s\\frames.csv", dir);
    f = fopen(path, "w");
    fprintf(f, "index,frame_id,ids_skipped_before,complete_us,interval_ms,phase\n");
    static const char *phaseName[] = {"background", "slow_horizontal", "slow_vertical", "fast"};
    for (size_t i = 0; i < info.size(); i++)
        fprintf(f, "%zu,%llu,%llu,%.1f,%.3f,%s\n", i, (unsigned long long)info[i].id,
                (unsigned long long)(i ? info[i].id - info[i - 1].id - 1 : 0), info[i].doneUs,
                i ? (info[i].doneUs - info[i - 1].doneUs) / 1000 : 0.0, phaseName[info[i].phase]);
    fclose(f);
    sprintf(path, "%s\\rows.csv", dir);
    f = fopen(path, "w");
    fprintf(f, "index,frame_id,rows_readable,us\n");
    for (auto &x : batches) fprintf(f, "%zu,%llu,%d,%.1f\n", x.frame, (unsigned long long)x.id, x.rows, x.us);
    fclose(f);
    uint64_t skipped = 0;
    double lo = 1e9, hi = 0;
    for (size_t i = 1; i < info.size(); i++) {
        skipped += info[i].id - info[i - 1].id - 1;
        const double d = (info[i].doneUs - info[i - 1].doneUs) / 1000;
        lo = (std::min)(lo, d), hi = (std::max)(hi, d);
    }
    const double rate = info.size() > 1 ? (info.size() - 1) * 1e6 / (info.back().doneUs - info.front().doneUs) : 0;
    sprintf(path, "%s\\README.txt", dir);
    f = fopen(path, "w");
    fprintf(f,
        "PS3 Eye motion clip for denoiser comparisons (eyetest record, %s).\n\n"
        "frames.raw: %zu frames of %d x %d bytes, one after another in capture order, 8-bit raw Bayer exactly as the\n"
        "camera sent it: no black level removed, no dark frame subtraction, no processing of any kind. Pattern GRBG:\n"
        "even rows G R G R, odd rows B G B G. Rows top to bottom as sent: the picture is upright and not mirrored, as the\n"
        "sensor sees the scene (the finished picture is mirrored only with the Mirror setting, on by default).\n\n"
        "Held for the whole clip: %d fps (measured %.3f fps), exposure %d of 255 = %.2f ms (sensor lines / 2), gain %d of 63,\n"
        "white balance gains 128/128/128 (neutral), the sensor's own automatic exposure, gain and white balance off.\n"
        "Exposure and gain were chosen by our auto exposure in the first 3 s before recording (anti-flicker for 50 Hz, longer\n"
        "exposure allowed) and then held. The room is lit by an LED that pulses at 100 Hz, so faint horizontal light bands\n"
        "(a few %%) drift through the raw frames; band removal was not applied.\n\n"
        "frames.csv: per frame its camera frame id (counts every frame the camera started), how many ids were skipped\n"
        "before it (frames started but not completed, or missed), the PC time (microseconds from the recording's start,\n"
        "QueryPerformanceCounter) when its last USB transfer completed, the interval to the previous frame, and the phase.\n"
        "Phases (beeps for the person moving): background 0-3 s (empty view), slow_horizontal 3-8 s, slow_vertical 8-13 s,\n"
        "fast 13-%.0f s. Phases are by the time each frame completed, so a frame or two at each border may belong to the other.\n\n"
        "rows.csv: each time more rows of a frame became readable through the driver's row-by-row interface (the one the\n"
        "DirectShow filter uses), the number of complete rows and the PC time. Rows arrive in USB transfers, so they come in\n"
        "batches; frames that never completed have entries here but no index in frames.csv (index is then the next frame's).\n\n"
        "Frames: %zu recorded, ids skipped %llu, incomplete frames %zu, frames lost to broken USB payloads %llu.\n"
        "Interval %.3f-%.3f ms.\n",
        __DATE__, frames.size(), W, H, F, rate, s.exposure, expMs, s.gain, seconds, frames.size(), (unsigned long long)skipped,
        dropped.size(), (unsigned long long)bad, lo, hi);
    fclose(f);
    printf("%zu frames (%.3f fps measured), ids skipped %llu, incomplete %zu, bad payloads %llu, interval %.3f-%.3f ms\n",
           frames.size(), rate, (unsigned long long)skipped, dropped.size(), (unsigned long long)bad, lo, hi);
}

static int bench() {  // pipeline speed without the camera, warm caches
    ps3eye::Processor::toned = true;
    const int w = 640, h = 480;
    std::vector<uint8_t> bay(w * h), out(w * h * 3);
    for (int i = 0; i < w * h; i++) bay[i] = (uint8_t)(i * 2654435761u >> 24);
    ps3eye::Processor p;
    p.configure(w, h);
    const char *names[] = {"rgb", "yuy2", "i420"};
    uint16_t flat[ps3eye::kShadeN];
    for (uint16_t &g : flat) g = 6000;
    p.setShading(flat);
    for (int dn = 0; dn < 10; dn++)
        for (int f = 0; f < 3; f++) {
            Plain s;
            s.denoise = dn == 2 || dn == 7, s.demosaic = dn > 0, s.shading = dn == 3, s.flickerTube = dn == 5, s.sharpen = dn < 8 ? 0 : dn - 7;
            p.set(s);
            p.setLight(dn == 4 || dn == 5 || dn == 7 ? 459 : 0, 510);
            LARGE_INTEGER fq, a, b;
            QueryPerformanceFrequency(&fq);
            std::vector<uint8_t> frames[9];  // for the tube light: 90 fps, 6 % everywhere
            for (int k = 0; k < 9; k++) {
                frames[k] = bay;
                if (dn == 5) for (int i = 0; i < w * h; i++) frames[k][i] = ps3eye::Camera::encoded((int)(ps3eye::kBlackOut + (3000 + bay[i] * 20) * (1 + 0.06 * cos(2 * 3.14159265358979 * 5 / 9 * (k + i / w / 510.0)))));
            }
            auto turn = [&](int i) { if (dn == 6 || dn == 7) p.setExposure(i & 1 ? 127 : 508, i & 1 ? 2 : 1, i & 1 ? 0.25f : 1.0f); else p.setExposure(0); };
            for (int i = 0; i < (dn == 5 ? 90 : 20); i++) turn(i), p.process(frames[i % 9].data(), (Format)f, out.data(), true);
            QueryPerformanceCounter(&a);
            for (int i = 0; i < 300; i++) turn(i), p.process(frames[i % 9].data(), (Format)f, out.data(), true);
            QueryPerformanceCounter(&b);
            printf("%s%s: %.3f ms per 640x480 frame\n", names[f], dn == 0 ? " bilinear" : dn == 1 ? " sharp" : dn == 2 ? " sharp + noise filter" : dn == 3 ? " sharp + shading" : dn == 4 ? " sharp + band removal" : dn == 5 ? " sharp + band removal + tube light" : dn == 6 ? " sharp + two exposures" : dn == 8 ? " sharp + LumaSharpen" : dn == 9 ? " sharp + LumaSharpen, wider" : " sharp + two exposures + band removal + noise filter", (b.QuadPart - a.QuadPart) * 1000.0 / fq.QuadPart / 300);
        }
    return 0;
}

// eyetest pixelcap: the calibration on a dim white screen, as the settings app does it. eyetest pixelcpu: what evening them out costs.
static int pixelCommand(bool capture) {
    using namespace ps3eye;
    if (capture) {
        auto devs = testDevices();
        Camera cam;
        if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return 1; }
        const ULONGLONG t0 = GetTickCount64();
        const int r = capturePixels(cam, [&](const DarkProgress &d) { printf("\r  %d %% (%d fps) ", d.percent, d.fps); return true; });
        printf("\nresult %d (0 done, 1 too bright, 2 failed, 3 stopped, 4 too dark, 5 unsteady, 6 something in view), %.0f s\n", r, (GetTickCount64() - t0) / 1000.0);
        return r;
    }
    const int n = 640 * 480;
    std::vector<int16_t> off(n, 5);
    std::vector<uint8_t> in(n), out(n);
    std::vector<int8_t> by;
    spreadPixels(std::vector<int8_t>((size_t)kPixelLevels * n, 9), 640, by);
    for (int i = 0; i < n; i++) in[i] = (uint8_t)(20 + (i * 2654435761u >> 26));
    static EvenPixels e;
    evenPixelsFor(32ull | 128 << 8 | 128 << 16 | 128ull << 24, e);
    LARGE_INTEGER f, t[3];
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t[0]);
    for (int k = 0; k < 300; k++) for (int i = 0; i < n; i++) out[i] = Camera::encoded(Camera::linear(in[i]) - off[i]);
    QueryPerformanceCounter(&t[1]);
    for (int k = 0; k < 300; k++) for (int at = 0; at < n; at += 4084) evenPixels(&in[at], at, (std::min)(4084, n - at), 640, off.data(), by.data(), e, &out[at]);
    QueryPerformanceCounter(&t[2]);
    const double a = (t[1].QuadPart - t[0].QuadPart) * 1e3 / f.QuadPart / 300, b = (t[2].QuadPart - t[1].QuadPart) * 1e3 / f.QuadPart / 300;
    printf("dark frames only %.3f ms per 640x480 frame, with the pixels evened out %.3f ms: at 120 fps %.1f %% more of a core\n", a, b, (b - a) * 12);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);  // a crash then shows how far it came
    if (const char *x = getenv("PS3EYE_XFER")) ps3eye::Camera::transferBytes = atoi(x);  // test: bytes per queued USB read
    if (argc > 5 && !strcmp(argv[1], "replay")) return replay(argv[2], atoi(argv[3]), atoi(argv[4]), argv[5], argc > 6 ? atoi(argv[6]) : 1);
    if (argc > 1 && !strcmp(argv[1], "ghost")) { ps3eye::Processor::blackIn = ps3eye::kBlackOut; ghostBench(); return 0; }  // no self-test first: for trying changes
    // "selftest 1" and "selftest 2": halves of it, to run at the same time
    if (argc > 1 && (!strcmp(argv[1], "pixelcap") || !strcmp(argv[1], "pixelcpu"))) return pixelCommand(!strcmp(argv[1], "pixelcap"));
    const int part = argc > 2 && !strcmp(argv[1], "selftest") ? atoi(argv[2]) : 0;
    if (argc > 1 && !strcmp(argv[1], "bench")) return bench();
    if (part != 2) selfTest();  // 1 minute; the other 10 s
    if (part == 1) return 0;
    selfTest2();
    {  // No ghosting at full strength and high gain: a textured object half the picture wide, as a face or hand
        double t, m, st;
        ghostRun({"", 160, 200, 30, 16, 8, 12}, 100, t, m, st);
        printf("ghosting: trail %+.2f codes, moving noise %.2f, still noise %.2f (raw noise 6.3)\n", t, m, st);
        CHECK(fabs(t) < 1.5 && m < 3.5 && st < 2);  // 18 December filter: trail +14.8, moving 11.1
        ghostRun({"", 160, 200, 12, 6, 8, 0}, 100, t, m, st);  // a faint one, 1.5 times the noise
        printf("a faint object: trail %+.2f codes, moving noise %.2f, still noise %.2f\n", t, m, st);
        CHECK(fabs(t) < 1.5 && m < 2.2 && st < 1.5);
        // Automatic: the less light, the more frames, and cleaner for it than the fixed number, without more of a trail
        const GhostCase dark = {"", 160, 200, 20, 8, 7, 8, 7.75}, bright = {"", 160, 200, 25, 10, 1.5, 12};
        double t2, m2, st2;
        const double few = ghostRun(bright, 50, t, m, st, nullptr, true), many = ghostRun(dark, 50, t, m, st, nullptr, true), fixed = ghostRun(dark, 50, t2, m2, st2);
        printf("frames averaged: bright %.0f, dark %.0f (fixed %.0f); dark: trail %+.2f (%+.2f), moving noise %.2f (%.2f), still noise %.2f (%.2f)\n", few, many, fixed, t, t2, m, m2, st, st2);
        // Before Processor::patches (and calm before it) what moves had 2.32 (2.14); it does a little more for the fixed number, whose averages are younger.
        CHECK(few < many / 2 && many > 3 * fixed && fabs(t) < 1 && m < 2 && m < m2 * 1.25 && st < st2);
    }
    printf("self-test passed\n");
    ps3eye::Processor::blackIn = ps3eye::kBlackIn;  // from here on the frames are a camera's
    ps3eye::Processor::toned = true;
    if (argc > 3 && !strcmp(argv[1], "set")) {  // eyetest set NAME VALUE [CAMERA NUMBER]: one setting, saved as the apps save it
        const std::wstring camera = ps3eye::cameraNumbered(argc > 4 ? atoi(argv[4]) : 1);
        wchar_t name[64];
        MultiByteToWideChar(CP_ACP, 0, argv[2], -1, name, 64);
        ps3eye::Settings s = ps3eye::loadSettings(camera);
        for (int i = 0; i < ps3eye::kNumFields; i++)
            if (!wcscmp(ps3eye::kFields[i].name, name)) {
                s.*ps3eye::kFields[i].p = atoi(argv[3]);
                ps3eye::saveSettings(s, camera);
                printf("%s = %d\n", argv[2], ps3eye::loadSettings(camera).*ps3eye::kFields[i].p);
                return 0;
            }
        printf("no setting %s\n", argv[2]);
        return 2;
    }
    if (argc > 1 && !strcmp(argv[1], "selftest")) return 0;
    if (argc > 1 && !strcmp(argv[1], "micstate")) {  // [arm]: a stuck chip restarts after the next USB sleep; first idle, then filming
        auto devs = testDevices();
        ps3eye::Camera cam;
        if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return 1; }
        const bool idle = cam.soundStuck();
        if (argc > 2) { cam.restartOnWake(); printf("sound %s, restarts on wake\n", idle ? "stuck" : "alive"); return 0; }
        const bool ran = cam.start(640, 60);
        Sleep(500);
        ULONGLONG t0 = GetTickCount64();
        const bool filming = cam.soundStuck();
        printf("sound: %s, while filming (%d): %s, %llu ms\n", idle ? "stuck" : "alive", ran, filming ? "stuck" : "alive", GetTickCount64() - t0);
        return 0;
    }
    if (argc > 1 && (!strcmp(argv[1], "darkcap") || !strcmp(argv[1], "biascap"))) {  // what the settings app does
        auto devs = testDevices();
        ps3eye::Camera cam;
        if (devs.empty() || !cam.open(devs[0])) { printf("no camera, or it is in use\n"); return 1; }
        ULONGLONG t0 = GetTickCount64();
        const int w1 = argc > 3 ? atoi(argv[2]) : 0, f1 = argc > 3 ? atoi(argv[3]) : 0;  // one mode, or every mode
        int last = 0;
        if (cam.camera().empty()) cam.recognise();
        const ps3eye::DarkModes modes = w1 ? ps3eye::DarkModes{ps3eye::darkMode(w1, f1)} : argv[1][0] == 'b' ? ps3eye::biasModes(cam.camera()) : ps3eye::darkModes();
        int r = ps3eye::captureDark(cam, modes, [&](const ps3eye::DarkProgress &d) {
            const int percent = d.percent, w = d.width, f = d.fps;
            if (w * 1000 + f != last) printf("  %d %%: %dx%d at %d fps (%.0f s)\n", percent, w, w * 3 / 4, f, (GetTickCount64() - t0) / 1000.0), last = w * 1000 + f;
            return true;
        }, argv[1][0] == 'b');
        printf("result %d (0 done, 1 too bright, 2 failed, 3 stopped), %d modes saved, %.0f s\n", r, ps3eye::darkCount(cam.camera(), argv[1][0] == 'b'), (GetTickCount64() - t0) / 1000.0);
        return r;
    }
    if (argc > 4 && !strcmp(argv[1], "darkcheck") && !strcmp(argv[4], "boost")) { darkBoostCheck(atoi(argv[2]), atoi(argv[3])); return 0; }
    if (argc > 3 && !strcmp(argv[1], "liftcheck")) { liftCheck(atoi(argv[2]), atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 0, argc < 6 || atoi(argv[5])); return 0; }
    if (argc > 1 && !strcmp(argv[1], "darkcheck")) { darkCheck(argc > 2 ? atoi(argv[2]) : 640, argc > 3 ? atoi(argv[3]) : 60, argc > 4 ? atoi(argv[4]) : 0); return 0; }
    if (argc > 1 && !strcmp(argv[1], "blackjitter")) { blackJitter(argc > 2 ? atoi(argv[2]) : 60, argc > 3 ? argv[3] : nullptr, argc > 4 ? atoi(argv[4]) : 63, argc > 5 ? atoi(argv[5]) : 254); return 0; }
    if (argc > 1 && !strcmp(argv[1], "darkstudy")) { darkStudy(argc > 2 ? argv[2] : "study"); return 0; }
    if (argc > 1 && !strcmp(argv[1], "sweep")) { noiseSweep(argc > 2 ? argv[2] : nullptr, argc > 3 ? atoi(argv[3]) : 1); return 0; }
    if (argc > 1 && !strcmp(argv[1], "light")) { clockLight(argc > 2 ? argv[2] : "light"); return 0; }
    if (argc > 1 && !strcmp(argv[1], "boost")) { boostTest(argc > 2 ? atoi(argv[2]) : 640, argc > 3 ? atoi(argv[3]) : 60); return 0; }
    if (argc > 1 && !strcmp(argv[1], "darkwb")) { darkWb(); return 0; }
    if (argc > 1 && !strcmp(argv[1], "darkrep")) { darkRepeat(argc > 2 ? atoi(argv[2]) : 640, argc > 3 ? atoi(argv[3]) : 75, argc > 4 ? argv[4] : nullptr); return 0; }
    if (argc > 1 && !strcmp(argv[1], "handover")) return handOver(argc > 2 ? atoi(argv[2]) : 640, argc > 3 ? atoi(argv[3]) : 60) ? 0 : 1;
    if (argc > 1 && !strcmp(argv[1], "aetest")) { aeTest(argc > 2 ? atoi(argv[2]) : 640, argc > 3 ? atoi(argv[3]) : 60); return 0; }
    if (argc > 1 && !strcmp(argv[1], "bandlive")) { bandLive(argc > 2 ? atoi(argv[2]) : 60, argc > 3 ? atoi(argv[3]) : 640, argc > 4 && !strcmp(argv[4], "user")); return 0; }
    if (argc > 1 && !strcmp(argv[1], "flicker")) { flickerFrames(argc > 2 ? argv[2] : "flicker", argc > 3 ? atoi(argv[3]) : 60, argc > 4 ? atoi(argv[4]) : 16); return 0; }
    if (argc > 1 && !strcmp(argv[1], "record")) { recordMotion(argc > 2 ? argv[2] : "motion", argc > 3 ? atoi(argv[3]) : 640, argc > 4 ? atoi(argv[4]) : 60, argc > 5 ? atof(argv[5]) : 17); return 0; }
    if (argc > 1 && !strcmp(argv[1], "scene")) { sceneSurvey(argc > 2 ? argv[2] : "scene"); return 0; }
    if (argc > 1 && !strcmp(argv[1], "dark")) { darkSurvey(argc > 2 ? argv[2] : "dark"); return 0; }
    int w = argc > 1 ? atoi(argv[1]) : 640, fps = argc > 2 ? atoi(argv[2]) : 75;
    double secs = argc > 3 ? atof(argv[3]) : 3;
    const char *fmtName = argc > 6 ? argv[6] : "i420";
    Format fmt = !strcmp(fmtName, "rgb") ? Format::RGB24 : !strcmp(fmtName, "yuy2") ? Format::YUY2 : Format::I420;
    Plain s;
    s.autoExposure = !(argc > 5 && strcmp(argv[5], "auto"));
    s.whiteBalance = s.autoExposure ? ps3eye::kWbAuto : ps3eye::kWbManual;
    if (argc > 5 && strcmp(argv[5], "auto") && sscanf(argv[5], "%d,%d", &s.exposure, &s.gain) != 2) s.exposure = 240, s.gain = ps3eye::gainStep(16);
    if (argc > 7 && atoi(argv[7]) > 0) s.denoise = 1, s.denoiseStrength = atoi(argv[7]);
    if (argc > 8) s.demosaic = atoi(argv[8]);  // 1 sharp (default), 0 bilinear
    if (argc > 9 && argv[9][0] == 'k') s.whiteBalance = ps3eye::kWbKelvin, s.kelvin = atoi(argv[9] + 1);  // k2700: Kelvin
    else if (argc > 9) sscanf(argv[9], "%d,%d,%d", &s.red, &s.green, &s.blue);  // manual white balance gains

    auto devs = testDevices();
    printf("%zu PS3 Eye(s)\n", devs.size());
    if (devs.empty()) return 1;
    ps3eye::Camera cam;
    cam.setSettings(s);
    if (!cam.open(devs[0])) { printf("open failed: %lu\n", GetLastError()); return 1; }
    cam.start(w, fps);
    w = cam.width();
    int h = cam.height();
    printf("streaming %dx%d at %d fps, %s, noise filter %s\n", w, h, cam.fps(), fmtName, s.denoise ? argv[7] : "off");
    ps3eye::Processor proc;
    proc.configure(w, h);
    proc.set(s);
    proc.setLight(ps3eye::AutoControl::bandPeriod(s, w, cam.fps()), cam.frameLines());
    std::vector<uint8_t> out(ps3eye::frameBytes(fmt, w, h)), prevY(w * h);
    LARGE_INTEGER f, t0, now, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    ps3eye::AutoControl autoControl;
    int n = 0, nd = 0, dropped = 0, flickerFrames = 0;
    std::vector<double> rowMean(h), rowSum(h), rowSq(h);
    double change = 0, procMs = 0, procMax = 0, minI = 1e9, maxI = 0;
    int64_t first = 0, last = 0;
    DWORD faults0 = 0;
    double rk0 = 0, ru0 = 0, rk1 = 0, ru1 = 0;
    int64_t q30 = 0;
    const uint8_t *lastBay = nullptr;
    do {
        // Row by row as the frame arrives; `ms` is how long processing runs past the frame's end.
        int64_t q;
        uint64_t id;
        const uint8_t *bay = cam.beginFrame(&id, 1000);
        if (!bay) { printf("timeout\n"); break; }
        follow(proc, cam.live());
        proc.begin(fmt, out.data(), true);
        int r = 0;
        bool done = false;
        while (!done && (r = cam.waitRows(id, r + 1, &q, 500)) >= 0) done = proc.rows(bay, r);
        QueryPerformanceCounter(&b);
        if (!done) { dropped++; continue; }
        lastBay = bay;
        autoControl.frame(bay, w, h, cam.fps(), cam, s);
        if (argc > 10 && n % atoi(argv[10]) == 0) {  // controller trace, every argv[10] frames
            ps3eye::Camera::Live l = cam.live();
            ps3eye::RawStats st = ps3eye::rawStats(bay, w, h);
            printf("  frame %3d: y %.0f clipped %.3f, lines %d gain 0x%02X, lift %.2f, wb %d/%d/%d\n", n, st.y, st.clipped, autoControl.sent().lines, autoControl.sent().gain & 0xFF, l.lift, l.red, l.green, l.blue);
        }
        {  // flicker: how much each row's brightness, relative to the frame's, changes over time
            double fm = 0;
            for (int y = 0; y < h; y++) {
                const uint8_t *row = bay + (size_t)y * w;
                double sum = 0;
                for (int x = 0; x < w; x += 2) sum += row[x + (y & 1)];  // green
                rowMean[y] = sum / (w / 2), fm += rowMean[y];
            }
            fm /= h;
            if (n < 60) fm = 0;  // skip the first second: auto exposure settling
            for (int y = 0; y < h && fm > 1; y++) { double r = rowMean[y] / fm; rowSum[y] += r, rowSq[y] += r * r; }
            flickerFrames += fm > 1;
        }
        double ms = (b.QuadPart - q) * 1000.0 / f.QuadPart;
        if (n == 0) first = q;
        else {
            double iv = (q - last) * 1000.0 / f.QuadPart;
            minI = iv < minI ? iv : minI, maxI = iv > maxI ? iv : maxI;
            if (iv > 1800.0 / cam.fps()) printf("  gap of %.1f ms at %.2f s\n", iv, (q - first) * 1.0 / f.QuadPart);
        }
        last = q;
        if (n == 30) faults0 = pageFaults(), cam.readerCpu(rk0, ru0), q30 = q;  // steady state from here on
        if (n >= 30) {
            procMs += ms, procMax = ms > procMax ? ms : procMax;
            if (fmt != Format::RGB24) {  // mean |Y difference| to the previous frame
                long d = 0;
                const uint8_t *y = out.data();
                for (int i = 0, step = fmt == Format::YUY2 ? 2 : 1; i < w * h; i++) d += abs(y[i * step] - prevY[i]);
                if (n > 30) change += (double)d / (w * h), nd++;
                for (int i = 0, step = fmt == Format::YUY2 ? 2 : 1; i < w * h; i++) prevY[i] = y[i * step];
            }
        }
        n++;
        QueryPerformanceCounter(&now);
    } while ((now.QuadPart - t0.QuadPart) < secs * f.QuadPart);
    DWORD faults = n > 30 ? pageFaults() - faults0 : 0;
    cam.readerCpu(rk1, ru1);
    ps3eye::Camera::Live lv = cam.live();
    cam.stop();
    if (lastBay) {  // raw means per Bayer colour (GRBG), and what auto exposure / white balance chose
        double sum[4] = {};
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) sum[(y & 1) * 2 + (x & 1)] += lastBay[(size_t)y * w + x];
        double q = w * h / 4.0;
        printf("raw means R %.1f G %.1f B %.1f; sensor exposure %d gain %d, WB red %d green %d blue %d\n", sum[1] / q,
               (sum[0] + sum[3]) / 2 / q, sum[2] / q, lv.exposure, lv.gain, lv.red, lv.green, lv.blue);
    }
    printf("bad frames %llu, dropped while processing %d\n", cam.badFrames.load(), dropped);
    if (n > 1) printf("%d frames, %.2f fps, interval %.2f-%.2f ms\n", n, (n - 1) * (double)f.QuadPart / (last - first), minI, maxI);
    if (n > 30) printf("done %.2f ms after the frame's end (mean), %.2f max; page faults while streaming %lu\n", procMs / (n - 30), procMax, faults);
    if (n > 30 && last > q30) {
        double s = (last - q30) / (double)f.QuadPart;
        printf("USB reader thread: kernel %.2f %%, user %.2f %% of one core\n", (rk1 - rk0) / s / 10, (ru1 - ru0) / s / 10);
    }
    if (nd) printf("frame-to-frame change of Y %.2f\n", change / nd);
    if (flickerFrames > 10) {  // banding from flickering light moves through the rows from frame to frame
        double f = 0;
        for (int y = 0; y < h; y++) {
            double m = rowSum[y] / flickerFrames;
            f += sqrt(fmax(0, rowSq[y] / flickerFrames - m * m));
        }
        printf("flicker (row brightness change over time) %.2f %%\n", 100 * f / h);
    }
    if (argc > 4 && strcmp(argv[4], "-") && lastBay) {
        std::vector<uint8_t> bgr(w * h * 3);
        proc.process(lastBay, Format::RGB24, bgr.data(), true);  // the last frame stays lent out
        saveBmp(argv[4], w, h, bgr.data());
    }
    return n > 1 ? 0 : 1;
}
