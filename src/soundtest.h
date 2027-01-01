// The settings app's sound test: records the four microphones untouched, then plays them in a loop through the same
// clean-up as the microphone effect (MicClean), so every settings change is heard at once, on the same words.
// The recording is only in memory. All work is done on one thread of its own; the window asks how it goes.
#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "micclean.h"
#include "miclight.h"

namespace ps3eye {

// Prepares a recording (interleaved frames) to repeat from frame `fade` without a click: its end fades into the part before that.
inline void makeLoop(std::vector<float> &x, int ch, int fade) {
    const size_t tail = x.size() / ch - fade;
    for (int i = 0; i < fade; i++) {
        const double a = 1.5707963267949 * (i + 0.5) / fade;  // equal power, so the noise keeps its level
        for (int c = 0; c < ch; c++) x[(tail + i) * ch + c] = (float)(x[(tail + i) * ch + c] * cos(a) + x[i * ch + c] * sin(a));
    }
}

class SoundTest {
public:
    enum State { kIdle, kRecording, kPlaying };
    static constexpr int kSeconds = 10;

    ~SoundTest() { stop(); }
    State state() const { return (State)state_.load(); }
    int secondsLeft() const { return left_; }
    const wchar_t *error() const { return error_; }  // of the last recording or playback; nullptr: none
    bool recorded() const { return state() != kRecording && has_; }

    // `camera`: whose settings are heard; `port`: where it is (cameraId), for its light.
    void record(const std::wstring &micId, const std::wstring &camera, const std::wstring &port) { start(kRecording, micId, camera, port); }
    void finishRecording() { finish_ = true; }  // plays what has been recorded so far
    void play(const std::wstring &camera) { if (has_) start(kPlaying, L"", camera); }
    void giveRemoved(bool on) { removed_ = on; }  // play only what the noise filter takes away; at once, also while playing
    // What was played since the last call: the untouched microphone 1, the same cleaned, and what was taken away.
    void played(std::vector<float> &raw, std::vector<float> &clean, std::vector<float> &removed) {
        std::lock_guard<std::mutex> lk(tapLock_);
        raw.swap(tap_[0]), clean.swap(tap_[1]), removed.swap(tap_[2]);
        for (auto &t : tap_) t.clear();
    }
    void stop() {
        quit_ = true;
        if (thread_.joinable()) thread_.join();
    }

private:
    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    static constexpr int kRate = MicClean::kRate, kFade = kRate / 50, kSkip = kRate * 3 / 10;  // kSkip: the microphone starting up

    void start(State s, const std::wstring &micId, const std::wstring &camera, const std::wstring &port = L"") {
        stop();
        camera_ = camera;
        quit_ = finish_ = false, error_ = nullptr, left_ = kSeconds;
        state_ = s;
        thread_ = std::thread([=] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const wchar_t *e = nullptr;
            if (s == kRecording) has_ = false, e = doRecord(micId, MicLight::on(port)), has_ = !e;
            if (!e && !quit_) state_ = kPlaying, e = doPlay();
            error_ = e;
            state_ = kIdle;
            if (SUCCEEDED(co)) CoUninitialize();
        });
    }

    const wchar_t *doRecord(const std::wstring &id, MicLight &red) {
        const wchar_t *const failed = L"The microphone could not be opened.";
        Ptr<IMMDeviceEnumerator> en;
        Ptr<IMMDevice> dev;
        Ptr<IAudioClient2> client;
        Ptr<IAudioCaptureClient> cap;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
            FAILED(en->GetDevice(id.c_str(), &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, (void **)client.GetAddressOf())))
            return failed;
        AudioClientProperties raw = {sizeof raw};
        raw.Options = AUDCLNT_STREAMOPTIONS_RAW;  // without the effect
        if (FAILED(client->SetClientProperties(&raw))) return L"Windows can't record this microphone without effects.";
        WAVEFORMATEX *f = nullptr;
        if (FAILED(client->GetMixFormat(&f))) return failed;
        ch_ = f->nChannels;
        const bool ok = f->nSamplesPerSec == kRate && ch_ >= 1 && ch_ <= MicClean::kMaxCh && f->wBitsPerSample == 32 &&
                        f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ((WAVEFORMATEXTENSIBLE *)f)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        const HRESULT hr = ok ? client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, f, nullptr) : S_OK;
        CoTaskMemFree(f);
        if (!ok) return L"The clean-up works at 16 kHz; this microphone is set to another format.";
        if (FAILED(hr) || FAILED(client->GetService(IID_PPV_ARGS(&cap))) || FAILED(client->Start())) return failed;
        struct Light { MicLight &l; ~Light() { l.stop(); } } light{red};
        red.start();  // raw recordings skip the effect, and so its light
        rec_.clear();
        size_t skip = (size_t)kSkip * ch_;
        const size_t want = (size_t)(kSeconds * kRate + kFade) * ch_;
        rec_.reserve(want + (size_t)kRate * ch_);
        const ULONGLONG until = GetTickCount64() + (kSeconds + 3) * 1000;  // a stalled microphone sends nothing, for ever
        while (rec_.size() < want && !finish_ && !quit_ && GetTickCount64() < until) {
            Sleep(10);
            BYTE *data;
            UINT32 frames;
            DWORD flags;
            HRESULT got;
            while ((got = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr)) == S_OK) {
                red.heard();
                const size_t n = (size_t)frames * ch_, s = n < skip ? n : skip;
                skip -= s;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) rec_.insert(rec_.end(), n - s, 0.f);
                else rec_.insert(rec_.end(), (float *)data + s, (float *)data + n);
                cap->ReleaseBuffer(frames);
            }
            if (FAILED(got)) return L"The microphone stopped while recording.";
            left_ = kSeconds - (int)(rec_.size() / ch_ / kRate);
        }
        client->Stop();
        if (rec_.empty()) return L"The microphone sends no sound: unplug the camera and plug it in again.";
        if (rec_.size() < (size_t)kRate / 2 * ch_) return L"Too short: talk for a few seconds.";
        makeLoop(rec_, ch_, kFade);
        pos_ = kFade;
        return nullptr;
    }

    // The next `frames` frames of the loop, cleaned or what that takes away, one channel; `tap` keeps both for played().
    // e: two of the same, the second giving what it takes away.
    void next(MicClean *e, float *out, int frames, bool tap = false) {
        float x[2][4 * MicClean::kMaxCh * 40];
        for (const size_t end = rec_.size() / ch_; frames > 0;) {
            int n = frames < 160 ? frames : 160;
            if (pos_ + n > end) n = (int)(end - pos_);
            for (int k = 0; k < 2; k++) e[k].process(&rec_[pos_ * ch_], x[k], n);
            for (int i = 0; i < n; i++) out[i] = x[removed_][i * ch_];
            if (tap) {
                std::lock_guard<std::mutex> lk(tapLock_);
                if (tap_[0].size() > kRate) for (auto &t : tap_) t.clear();  // nobody asks
                for (int i = 0; i < n; i++) tap_[0].push_back(rec_[(pos_ + i) * ch_]), tap_[1].push_back(x[0][i * ch_]), tap_[2].push_back(x[1][i * ch_]);
            }
            out += n, frames -= n, pos_ += n;
            if (pos_ >= end) pos_ = kFade;
        }
    }

    // Lets the clean-up learn the noise from the 3 s before the current place, as if it had been listening all along.
    void warmUp(MicClean *e) {
        const size_t len = rec_.size() / ch_ - kFade, back = 3 * kRate % len;
        const size_t at = pos_;
        pos_ = kFade + (at - kFade + len - back) % len;
        std::vector<float> none(back + (3 * kRate / len) * len);  // ends exactly at `at`
        next(e, none.data(), (int)none.size());
    }

    const wchar_t *doPlay() {
        const wchar_t *const failed = L"Could not play: check the speakers in Windows.";
        Ptr<IMMDeviceEnumerator> en;
        Ptr<IMMDevice> dev;
        Ptr<IAudioClient> client;
        Ptr<IAudioRenderClient> ren;
        WAVEFORMATEX f = {WAVE_FORMAT_IEEE_FLOAT, 1, kRate, kRate * 4, 4, 32, 0};
        UINT32 size = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
            FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)client.GetAddressOf())) ||
            FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      1500000, 0, &f, nullptr)) ||
            FAILED(client->GetBufferSize(&size)) || FAILED(client->GetService(IID_PPV_ARGS(&ren))))
            return failed;
        SettingsWatch watch;
        Settings s = loadSettings(camera_);
        auto e = std::make_unique<MicClean[]>(2);
        for (int k = 0; k < 2; k++) e[k].reset(ch_), e[k].set(s), e[k].giveRemoved(k);
        warmUp(e.get());
        for (bool started = false; !quit_;) {
            UINT32 queued = 0;
            BYTE *data;
            if (FAILED(client->GetCurrentPadding(&queued))) return failed;  // e.g. the speakers were unplugged
            if (size > queued) {
                if (FAILED(ren->GetBuffer(size - queued, &data))) return failed;
                next(e.get(), (float *)data, (int)(size - queued), true);
                ren->ReleaseBuffer(size - queued, 0);
            }
            if (!started && FAILED(client->Start())) return failed;
            started = true;
            if (WaitForSingleObject(watch.event(), 20) != WAIT_OBJECT_0) continue;
            watch.rearm();
            const Settings o = s;
            s = loadSettings(camera_);
            for (int k = 0; k < 2; k++) e[k].set(s);
            if (s.micClean != o.micClean || s.micNoise != o.micNoise) warmUp(e.get());  // these start the clean-up afresh
        }
        client->Stop();
        return nullptr;
    }

    std::thread thread_;
    std::atomic<int> state_{kIdle}, left_{0};
    std::atomic<bool> quit_{false}, finish_{false}, has_{false}, removed_{false};
    std::atomic<const wchar_t *> error_{nullptr};
    std::mutex tapLock_;
    std::vector<float> tap_[3];
    std::vector<float> rec_;  // used by the thread only
    std::wstring camera_;
    int ch_ = 1;
    size_t pos_ = 0;
};

} // namespace ps3eye
