// A window's picture, drawn with Direct2D on the graphics card and handed to the screen through a swap chain: pictures are finished
// before they show and change with the screen's refresh. For a thread that does nothing else; not for the window's own thread, which
// it would hold up until the screen is ready.
#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <initializer_list>

namespace ps3eye {

// The graphics card, for all canvases of one thread: its driver takes 36 MB of memory and 30 MB of the card's own each time it is asked.
struct Card {
    Microsoft::WRL::ComPtr<ID3D11Device> d3d;
    Microsoft::WRL::ComPtr<ID2D1Device> d2d;
    bool ready() {
        if (d3d && d2d && SUCCEEDED(d3d->GetDeviceRemovedReason())) return true;
        d3d.Reset(), d2d.Reset();
        for (D3D_DRIVER_TYPE t : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
            if (!d3d) D3D11CreateDevice(nullptr, t, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        return d3d && SUCCEEDED(d3d.As(&dxgi)) && SUCCEEDED(D2D1CreateDevice(dxgi.Get(), nullptr, &d2d));
    }
    void tidy() {  // what was let go of goes back to Windows now, and what Direct2D and the driver keep for later
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> now;
        Microsoft::WRL::ComPtr<IDXGIDevice3> dxgi;
        if (!d3d || !d2d) return;
        d2d->ClearResources();
        d3d->GetImmediateContext(&now), now->ClearState(), now->Flush();
        if (SUCCEEDED(d3d.As(&dxgi))) dxgi->Trim();
    }
};

class Canvas {
public:
    explicit Canvas(Card &card) : card_(card) {}
    ~Canvas() { drop(); }
    // Gets the window's canvas ready at its present size. False: not possible now.
    bool ready(HWND hwnd) {
        RECT rc;
        if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return false;
        const UINT w = rc.right, h = rc.bottom;
        if (!to_ && !make(hwnd)) { drop(); return false; }
        if (w == w_ && h == h_) return true;
        to_->SetTarget(nullptr);
        ComPtr<IDXGISurface> back;
        ComPtr<ID2D1Bitmap1> target;
        if (FAILED(chain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, kFlags)) || FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(&back))) ||
            FAILED(to_->CreateBitmapFromDxgiSurface(back.Get(), D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                    {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96, 96), &target))) { drop(); return false; }
        to_->SetTarget(target.Get());
        w_ = w, h_ = h;
        return true;
    }
    // Waits until the screen takes another picture. Returns when that will show, in seconds: what moves goes by this, not by when the
    // thread woke up or how many pictures there were, so a late picture has moved further and nothing runs slower.
    double wait() {
        WaitForSingleObject(turn_, 200);
        LARGE_INTEGER now, f;
        QueryPerformanceFrequency(&f), QueryPerformanceCounter(&now);
        DWM_TIMING_INFO i = {sizeof i};
        const long long t = now.QuadPart, every = SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &i)) ? (long long)i.qpcRefreshPeriod : 0,
                        since = t - (long long)i.qpcVBlank;
        const bool sane = every > 0 && since > -f.QuadPart && since < f.QuadPart;
        long long at = sane ? t + every - ((since % every) + every) % every : t;  // the next refresh
        if (sane && at < at_ + every / 2 && at_ < at + 2 * every) at = at_ + every;  // woken just before a refresh: not that one again
        return (double)(at_ = at) / f.QuadPart;
    }
    ID2D1DeviceContext *to() const { return to_.Get(); }  // between BeginDraw and show(). Null: what was made with it is lost too
    void show() {
        const HRESULT drawn = to_->EndDraw(), hr = chain_->Present(1, 0);
        if (FAILED(drawn) || FAILED(hr)) drop();  // the graphics card was reset, or its driver changed
        else if (hr == DXGI_STATUS_OCCLUDED) Sleep(50);
    }
    void drop() {
        if (to_) to_->SetTarget(nullptr);
        to_.Reset(), chain_.Reset();
        if (turn_) CloseHandle(turn_), turn_ = nullptr;
        w_ = h_ = 0;
    }

private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    static constexpr UINT kFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    bool make(HWND hwnd) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        ComPtr<IDXGISwapChain1> chain;
        if (!card_.ready() || FAILED(card_.d3d.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM, d.SampleDesc.Count = 1, d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2, d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, d.Flags = kFlags;
        if (FAILED(factory->CreateSwapChainForHwnd(card_.d3d.Get(), hwnd, &d, nullptr, nullptr, &chain)) || FAILED(chain.As(&chain_))) return false;
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES);
        chain_->SetMaximumFrameLatency(1);  // drawn just in time, not queued up
        turn_ = chain_->GetFrameLatencyWaitableObject();
        return SUCCEEDED(card_.d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &to_));
    }
    Card &card_;
    ComPtr<IDXGISwapChain2> chain_;
    ComPtr<ID2D1DeviceContext> to_;
    HANDLE turn_ = nullptr;
    long long at_ = 0;
    UINT w_ = 0, h_ = 0;
};

} // namespace ps3eye
