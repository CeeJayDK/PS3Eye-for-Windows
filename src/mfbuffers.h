// The media source's picture buffers, given out again once the program has let go of them. A new one of 600 KB for every picture
// cost 130 page faults, 8000 a second at 60 fps, as Windows takes blocks that large back each time.
#pragma once
#include <mfapi.h>
#include <mfidl.h>
#include <vector>

class Buffers {
public:
    explicit Buffers(DWORD bytes) : bytes_(bytes) {}
    ~Buffers() { for (IMFMediaBuffer *b : all_) b->Release(); }  // what a program still holds lives on with it
    Buffers(const Buffers &) = delete;
    Buffers &operator=(const Buffers &) = delete;
    HRESULT get(IMFMediaBuffer **out) {  // the caller's to release
        for (IMFMediaBuffer *b : all_) {
            if (b->AddRef() == 2) { *out = b; return S_OK; }  // ours and the caller's: nobody else has it
            b->Release();
        }
        const HRESULT hr = MFCreateMemoryBuffer(bytes_, out);
        if (SUCCEEDED(hr) && all_.size() < kMost) (*out)->AddRef(), all_.push_back(*out);
        return hr;
    }

private:
    static constexpr size_t kMost = 8;  // a program that holds more gets new ones, as before
    const DWORD bytes_;
    std::vector<IMFMediaBuffer *> all_;  // the first free one is taken, so only as many get used as the program holds
};
