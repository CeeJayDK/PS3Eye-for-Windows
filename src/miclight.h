// Blinks the camera's red light while its microphone records: 1 s on, 1 s off. Steady red means the camera records.
// There is deliberately no setting for it: whoever could switch it off could listen unseen.
// The camera is opened only for the moment it takes to switch the light. While a program films, that fails, so the
// light stays steady; when it stops, the blinking takes over at the next second.
#pragma once
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include "usb.h"

namespace ps3eye {

class MicLight {
public:
    // Of the camera on this USB port (cameraId); empty, if Windows didn't say which: of them all.
    static MicLight &on(const std::wstring &port) {
        static std::mutex lock;
        static auto *all = new std::map<std::wstring, MicLight>;  // never destroyed: the process may end while one blinks
        std::lock_guard<std::mutex> lk(lock);
        MicLight &l = (*all)[port];
        if (!l.port_) l.port_ = &all->find(port)->first;
        return l;
    }

    void start() {  // one call for each recording, with a stop() for each
        std::lock_guard<std::mutex> lk(lock_);
        if (users_++) return;
        quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (quit_) thread_ = std::thread([this] { run(); });
    }
    void stop() {
        std::lock_guard<std::mutex> lk(lock_);
        if (--users_ || !quit_) return;
        SetEvent(quit_);
        thread_.join();
        CloseHandle(quit_), quit_ = nullptr;
    }
    void heard() { sounds_.fetch_add(1, std::memory_order_relaxed); }  // each time sound comes in; fine on an audio thread

private:
    void run() {
        uint32_t seen = sounds_;
        ULONGLONG begun = 0, last = 0;
        bool lit = false;
        for (bool quit = false; !quit;) {
            quit = WaitForSingleObject(quit_, 100) == WAIT_OBJECT_0;
            const ULONGLONG now = GetTickCount64();
            if (const uint32_t n = sounds_; n != seen) {
                if (!last || now - last > 500) begun = now;
                seen = n, last = now;
            }
            const bool on = !quit && last && now - last <= 500 && (now - begun) / 1000 % 2 == 0;
            if (on == lit) continue;
            lit = on;
            for (const auto &path : listDevices()) {
                if (!port_->empty() && cameraId(path) != *port_) continue;
                HANDLE file;
                WINUSB_INTERFACE_HANDLE usb;
                if (openUsb(path, file, usb, 20)) redLight(usb, on), closeUsb(file, usb);
            }
        }
    }

    const std::wstring *port_ = nullptr;
    std::mutex lock_;
    int users_ = 0;
    HANDLE quit_ = nullptr;
    std::thread thread_;
    std::atomic<uint32_t> sounds_{0};
};

} // namespace ps3eye
