#include "viewer_window.hpp"
#include "logger.hpp"

#include <d3dcompiler.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ipadlink::win {

namespace {

constexpr const char* kTag = "viewer";
constexpr const wchar_t* kWindowClass = L"iPadLinkViewerWindow";

constexpr UINT_PTR kTimerHud = 1;
constexpr UINT kMenuFullscreen = 1001;
constexpr UINT kMenuAlwaysOnTop = 1002;
constexpr UINT kMenuScreenshot = 1003;
constexpr UINT kMenuMute = 1004;
constexpr UINT kMenuVolUp = 1005;
constexpr UINT kMenuVolDown = 1006;
constexpr UINT kMenuToggleHud = 1007;
constexpr UINT kMenuIpadHome = 1008;
constexpr UINT kMenuSwitchMod1 = 1009;
constexpr UINT kMenuClose = 1010;

struct QuadCB {
    float scaleX;
    float scaleY;
    float pad0;
    float pad1;
};

constexpr const char* kQuadShader = R"(
cbuffer QuadCB : register(b0) {
    float2 gScale;
    float2 gPad;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    float2 corner = float2((id & 1) ? 1.0 : 0.0, (id & 2) ? 1.0 : 0.0);
    float2 ndc = float2((corner.x * 2.0 - 1.0) * gScale.x,
                        (1.0 - corner.y * 2.0) * gScale.y);
    VSOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = corner;
    return o;
}

Texture2D gTex : register(t0);
SamplerState gSamp : register(s0);

float4 PSMain(VSOut i) : SV_Target {
    return gTex.Sample(gSamp, i.uv);
}
)";

std::wstring ensurePicturesDir() {
    PWSTR pics = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics)) && pics) {
        dir = std::wstring(pics) + L"\\iPadLink";
        CoTaskMemFree(pics);
    } else {
        dir = L".\\Screenshots";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

}  // namespace

ViewerWindow::ViewerWindow(BleHidPeripheral& ble, WasapiAudio& audio)
    : ble_(ble), audio_(audio) {}

ViewerWindow::~ViewerWindow() {
    destroy();
}

bool ViewerWindow::create(HINSTANCE hInstance, ModeSwitchCallback onSwitchToMod1,
                          CloseCallback onClose, ConfigChangedCallback onConfigChanged) {
    hInstance_ = hInstance;
    onSwitchToMod1_ = std::move(onSwitchToMod1);
    onClose_ = std::move(onClose);
    onConfigChanged_ = std::move(onConfigChanged);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &ViewerWindow::wndProc;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0, kWindowClass, L"iPadLink — iPad → Windows",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 900,
        nullptr, nullptr, hInstance_, this);
    if (!hwnd_) {
        IL_LOG_ERROR(kTag, "Failed to create viewer window.");
        return false;
    }

    // Dark title bar on Windows 11.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    // Register raw mouse input for smooth relative BLE HID mouse deltas when pointer is locked.
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.dwFlags = 0;
    rid.hwndTarget = hwnd_;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    if (!initD3D()) {
        destroy();
        return false;
    }

    SetTimer(hwnd_, kTimerHud, 500, nullptr);
    return true;
}

bool ViewerWindow::initD3D() {
    Microsoft::WRL::ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory5)))) {
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
            allowTearing_ = (tearing == TRUE);
        }
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL outFl{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   fls, ARRAYSIZE(fls), D3D11_SDK_VERSION,
                                   &device_, &outFl, &context_);
    if (FAILED(hr)) {
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                               fls, ARRAYSIZE(fls), D3D11_SDK_VERSION,
                               &device_, &outFl, &context_);
    }
    if (FAILED(hr)) {
        IL_LOG_ERROR(kTag, "Viewer D3D11CreateDevice failed.");
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
    if (FAILED(device_.As(&dxgiDev)) ||
        FAILED(dxgiDev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory2)))) {
        return false;
    }

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = std::max<UINT>(1, static_cast<UINT>(rc.right - rc.left));
    scd.Height = std::max<UINT>(1, static_cast<UINT>(rc.bottom - rc.top));
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    if (FAILED(factory2->CreateSwapChainForHwnd(device_.Get(), hwnd_, &scd, nullptr, nullptr, &swapChain_))) {
        IL_LOG_ERROR(kTag, "CreateSwapChainForHwnd failed.");
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuf;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
        device_->CreateRenderTargetView(backBuf.Get(), nullptr, &rtv_);
    }

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    if (FAILED(D3DCompile(kQuadShader, std::strlen(kQuadShader), nullptr, nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vsBlob, &errBlob)) ||
        FAILED(D3DCompile(kQuadShader, std::strlen(kQuadShader), nullptr, nullptr, nullptr,
                          "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob))) {
        return false;
    }
    if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    device_->CreateSamplerState(&sd, &linearSampler_);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(QuadCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device_->CreateBuffer(&cbd, nullptr, &quadCb_);
    return true;
}

void ViewerWindow::shutdownD3D() {
    std::lock_guard<std::mutex> lock(renderMutex_);
    latestFrameSrv_.Reset();
    latestFrameTex_.Reset();
    quadCb_.Reset();
    linearSampler_.Reset();
    ps_.Reset();
    vs_.Reset();
    rtv_.Reset();
    swapChain_.Reset();
    context_.Reset();
    device_.Reset();
}

void ViewerWindow::show(bool alwaysOnTop, bool showHud) {
    if (!hwnd_) {
        return;
    }
    alwaysOnTop_ = alwaysOnTop;
    showHud_ = showHud;
    SetWindowPos(hwnd_, alwaysOnTop_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    updateWindowTitle();
}

void ViewerWindow::hide() {
    releasePointerCapture();
    if (hwnd_) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void ViewerWindow::destroy() {
    releasePointerCapture();
    if (hwnd_) {
        KillTimer(hwnd_, kTimerHud);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    shutdownD3D();
}

bool ViewerWindow::isVisible() const noexcept {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE;
}

void ViewerWindow::resizeSwapChain(UINT w, UINT h) {
    if (!swapChain_ || w == 0 || h == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(renderMutex_);
    rtv_.Reset();
    const UINT flags = allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (SUCCEEDED(swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, flags))) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuf;
        if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
            device_->CreateRenderTargetView(backBuf.Get(), nullptr, &rtv_);
        }
    }
}

void ViewerWindow::presentTexture(ID3D11Texture2D* bgraTex, uint32_t srcWidth, uint32_t srcHeight, bool portrait) {
    if (!hwnd_ || !swapChain_ || !rtv_ || !context_ || !bgraTex || srcWidth == 0 || srcHeight == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(renderMutex_);

    // Keep an owned copy for PNG screenshots and window repaints.
    if (!latestFrameTex_ || frameW_ != srcWidth || frameH_ != srcHeight) {
        latestFrameSrv_.Reset();
        latestFrameTex_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = srcWidth;
        td.Height = srcHeight;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &latestFrameTex_)) ||
            FAILED(device_->CreateShaderResourceView(latestFrameTex_.Get(), nullptr, &latestFrameSrv_))) {
            return;
        }
        frameW_ = srcWidth;
        frameH_ = srcHeight;
    }
    framePortrait_ = portrait;
    context_->CopyResource(latestFrameTex_.Get(), bgraTex);

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const float winW = std::max(1.0f, static_cast<float>(rc.right - rc.left));
    const float winH = std::max(1.0f, static_cast<float>(rc.bottom - rc.top));
    const float srcAspect = static_cast<float>(srcWidth) / static_cast<float>(srcHeight);
    const float winAspect = winW / winH;

    QuadCB cb{1.0f, 1.0f, 0.0f, 0.0f};
    if (winAspect > srcAspect) {
        cb.scaleX = srcAspect / winAspect;
    } else {
        cb.scaleY = winAspect / srcAspect;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context_->Map(quadCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        context_->Unmap(quadCb_.Get(), 0);
    }

    const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ID3D11RenderTargetView* rtv = rtv_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->ClearRenderTargetView(rtv, clearColor);

    D3D11_VIEWPORT vp{};
    vp.Width = winW;
    vp.Height = winH;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &vp);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->IASetInputLayout(nullptr);

    ID3D11Buffer* cbs = quadCb_.Get();
    ID3D11ShaderResourceView* srv = latestFrameSrv_.Get();
    ID3D11SamplerState* samp = linearSampler_.Get();
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &cbs);
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    context_->PSSetShaderResources(0, 1, &srv);
    context_->PSSetSamplers(0, 1, &samp);
    context_->Draw(4, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    context_->PSSetShaderResources(0, 1, &nullSrv);

    const UINT presentFlags = allowTearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0;
    swapChain_->Present(0, presentFlags);
}

void ViewerWindow::updateStats(const ViewerStats& stats) {
    std::lock_guard<std::mutex> lock(statsMutex_);
    stats_ = stats;
}

void ViewerWindow::updateWindowTitle() {
    if (!hwnd_) {
        return;
    }
    ViewerStats s;
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        s = stats_;
    }
    wchar_t title[320];
    if (showHud_) {
        swprintf_s(title,
                   L"iPadLink — iPad → Windows | %.0f FPS | %.1f ms | %.1f Mbps | %ux%u %s | Ses:%d%%%s | %s",
                   s.fps, s.rttMs, s.mbps, s.width, s.height,
                   s.portrait ? L"Dikey" : L"Yatay",
                   static_cast<int>(audio_.volume() * 100.0f + 0.5f),
                   audio_.isMuted() ? L" (Sessiz)" : L"",
                   pointerCaptured_ ? L"[Fare/Klavye Kilitli — Ctrl+Alt: Çık]" : L"[Tıkla: iPad Kontrol]");
    } else {
        swprintf_s(title, L"iPadLink — iPad → Windows");
    }
    SetWindowTextW(hwnd_, title);
}

void ViewerWindow::toggleFullscreen() {
    if (!hwnd_) {
        return;
    }
    if (!isFullscreen_) {
        savedStyle_ = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
        GetWindowPlacement(hwnd_, &savedPlacement_);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_ & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd_, alwaysOnTop_ ? HWND_TOPMOST : HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            isFullscreen_ = true;
        }
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(hwnd_, alwaysOnTop_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        isFullscreen_ = false;
    }
}

void ViewerWindow::toggleAlwaysOnTop() {
    alwaysOnTop_ = !alwaysOnTop_;
    if (hwnd_) {
        SetWindowPos(hwnd_, alwaysOnTop_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    if (onConfigChanged_) {
        onConfigChanged_(alwaysOnTop_, showHud_, audio_.isMuted(), audio_.volume());
    }
}

void ViewerWindow::toggleHud() {
    showHud_ = !showHud_;
    updateWindowTitle();
    if (onConfigChanged_) {
        onConfigChanged_(alwaysOnTop_, showHud_, audio_.isMuted(), audio_.volume());
    }
}

void ViewerWindow::toggleMute() {
    audio_.setMuted(!audio_.isMuted());
    updateWindowTitle();
    if (onConfigChanged_) {
        onConfigChanged_(alwaysOnTop_, showHud_, audio_.isMuted(), audio_.volume());
    }
}

void ViewerWindow::adjustVolume(float delta) {
    audio_.setVolume(audio_.volume() + delta);
    updateWindowTitle();
    if (onConfigChanged_) {
        onConfigChanged_(alwaysOnTop_, showHud_, audio_.isMuted(), audio_.volume());
    }
}

bool ViewerWindow::saveScreenshotPng() {
    std::lock_guard<std::mutex> lock(renderMutex_);
    if (!latestFrameTex_ || !device_ || !context_ || frameW_ == 0 || frameH_ == 0) {
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    latestFrameTex_->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging))) {
        return false;
    }
    context_->CopyResource(staging.Get(), latestFrameTex_.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t fileName[128];
    swprintf_s(fileName, L"\\iPad_%04d%02d%02d_%02d%02d%02d.png",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring fullPath = ensurePicturesDir() + fileName;

    bool saved = false;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&wic)))) {
        Microsoft::WRL::ComPtr<IWICStream> stream;
        Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
        Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
        if (SUCCEEDED(wic->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(fullPath.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
            SUCCEEDED(frame->Initialize(nullptr))) {
            frame->SetSize(frameW_, frameH_);
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
            frame->SetPixelFormat(&fmt);
            std::vector<BYTE> contiguous(static_cast<size_t>(frameW_) * frameH_ * 4);
            for (UINT y = 0; y < frameH_; ++y) {
                std::memcpy(contiguous.data() + static_cast<size_t>(y) * frameW_ * 4,
                            static_cast<const BYTE*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                            static_cast<size_t>(frameW_) * 4);
            }
            if (SUCCEEDED(frame->WritePixels(frameH_, frameW_ * 4,
                                             static_cast<UINT>(contiguous.size()), contiguous.data())) &&
                SUCCEEDED(frame->Commit()) &&
                SUCCEEDED(encoder->Commit())) {
                saved = true;
            }
        }
    }

    context_->Unmap(staging.Get(), 0);
    if (saved) {
        IL_LOG_INFO(kTag, "Saved iPad screenshot PNG.");
    }
    return saved;
}

void ViewerWindow::capturePointer() {
    if (!hwnd_ || pointerCaptured_ || !ble_.isConnected()) {
        return;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    POINT tl{rc.left, rc.top};
    POINT br{rc.right, rc.bottom};
    ClientToScreen(hwnd_, &tl);
    ClientToScreen(hwnd_, &br);
    RECT clip{tl.x, tl.y, br.x, br.y};
    ClipCursor(&clip);
    ShowCursor(FALSE);
    pointerCaptured_ = true;
    mouseButtons_ = 0;
    updateWindowTitle();
}

void ViewerWindow::releasePointerCapture() {
    if (!pointerCaptured_) {
        return;
    }
    ClipCursor(nullptr);
    ShowCursor(TRUE);
    pointerCaptured_ = false;
    mouseButtons_ = 0;
    ble_.releaseAllKeys();
    updateWindowTitle();
}

void ViewerWindow::showContextMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (isFullscreen_ ? MF_CHECKED : 0), kMenuFullscreen, L"Tam Ekran (F11)");
    AppendMenuW(menu, MF_STRING | (alwaysOnTop_ ? MF_CHECKED : 0), kMenuAlwaysOnTop, L"Her Zaman Üstte (Ctrl+T)");
    AppendMenuW(menu, MF_STRING | (showHud_ ? MF_CHECKED : 0), kMenuToggleHud, L"İstatistik Başlığı (Ctrl+H)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuScreenshot, L"Ekran Görüntüsü Kaydet (PNG) (Ctrl+S)");
    AppendMenuW(menu, MF_STRING | (audio_.isMuted() ? MF_CHECKED : 0), kMenuMute, L"Sesi Sustur (Ctrl+M)");
    AppendMenuW(menu, MF_STRING, kMenuVolUp, L"Sesi Artır (+10%)");
    AppendMenuW(menu, MF_STRING, kMenuVolDown, L"Sesi Azalt (-10%)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (ble_.isConnected() ? 0 : MF_GRAYED), kMenuIpadHome, L"iPad Ana Ekran (Home)");
    AppendMenuW(menu, MF_STRING, kMenuSwitchMod1, L"Win → iPad Moduna Geç (Ctrl+Shift+M)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuClose, L"Pencereyi Kapat");

    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case kMenuFullscreen:  toggleFullscreen(); break;
        case kMenuAlwaysOnTop: toggleAlwaysOnTop(); break;
        case kMenuToggleHud:   toggleHud(); break;
        case kMenuScreenshot:  saveScreenshotPng(); break;
        case kMenuMute:        toggleMute(); break;
        case kMenuVolUp:       adjustVolume(0.10f); break;
        case kMenuVolDown:     adjustVolume(-0.10f); break;
        case kMenuIpadHome:    ble_.sendConsumerKey(0x0223); break;
        case kMenuSwitchMod1:  if (onSwitchToMod1_) onSwitchToMod1_(); break;
        case kMenuClose:       if (onClose_) onClose_(); break;
        default: break;
    }
}

LRESULT CALLBACK ViewerWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ViewerWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<ViewerWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ViewerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handleMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT ViewerWindow::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            resizeSwapChain(LOWORD(lp), HIWORD(lp));
            return 0;

        case WM_TIMER:
            if (wp == kTimerHud) {
                updateWindowTitle();
            }
            return 0;

        case WM_LBUTTONDBLCLK:
            if (!pointerCaptured_) {
                toggleFullscreen();
            }
            return 0;

        case WM_LBUTTONDOWN:
            if (!pointerCaptured_ && ble_.isConnected()) {
                capturePointer();
            }
            return 0;

        case WM_RBUTTONUP:
            if (!pointerCaptured_) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ClientToScreen(hwnd, &pt);
                showContextMenu(pt);
            }
            return 0;

        case WM_KILLFOCUS:
            releasePointerCapture();
            return 0;

        case WM_INPUT: {
            if (!pointerCaptured_ || !ble_.isConnected()) {
                break;
            }
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            if (size == 0 || size > 256) {
                return 0;
            }
            BYTE buf[256];
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) != size) {
                return 0;
            }
            auto* ri = reinterpret_cast<RAWINPUT*>(buf);
            if (ri->header.dwType == RIM_TYPEMOUSE) {
                const auto& m = ri->data.mouse;
                if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN)   mouseButtons_ |= 0x01;
                if (m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP)     mouseButtons_ &= ~0x01;
                if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN)  mouseButtons_ |= 0x02;
                if (m.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_UP)    mouseButtons_ &= ~0x02;
                if (m.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_DOWN) mouseButtons_ |= 0x04;
                if (m.usButtonFlags & RI_MOUSE_MIDDLE_BUTTON_UP)   mouseButtons_ &= ~0x04;

                int8_t wheel = 0;
                int8_t pan = 0;
                if (m.usButtonFlags & RI_MOUSE_WHEEL) {
                    short d = static_cast<short>(m.usButtonData);
                    wheel = static_cast<int8_t>(std::clamp(d / 120, -12, 12));
                }
                if (m.usButtonFlags & RI_MOUSE_HWHEEL) {
                    short d = static_cast<short>(m.usButtonData);
                    pan = static_cast<int8_t>(std::clamp(d / 120, -12, 12));
                }
                int dx = m.lLastX;
                int dy = m.lLastY;
                if (dx != 0 || dy != 0 || wheel != 0 || pan != 0 || m.usButtonFlags != 0) {
                    ble_.sendMouseReport(mouseButtons_,
                                         static_cast<int8_t>(std::clamp(dx, -127, 127)),
                                         static_cast<int8_t>(std::clamp(dy, -127, 127)),
                                         wheel, pan);
                }
            }
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const uint32_t vk = static_cast<uint32_t>(wp);
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

            // Release pointer capture immediately on Ctrl+Alt.
            if (pointerCaptured_ && ctrl && alt) {
                releasePointerCapture();
                return 0;
            }
            if (vk == VK_F11) {
                toggleFullscreen();
                return 0;
            }
            if (ctrl && shift && vk == 'M') {
                releasePointerCapture();
                if (onSwitchToMod1_) onSwitchToMod1_();
                return 0;
            }
            if (pointerCaptured_ && ble_.isConnected()) {
                if (ctrl && vk == 'H') {
                    ble_.sendConsumerKey(0x0223);  // iPad Home shortcut while captured
                    return 0;
                }
                ble_.sendKeyboardKey(vk, true, mapCtrlToCmd_);
                return 0;
            }
            if (ctrl && vk == 'T') { toggleAlwaysOnTop(); return 0; }
            if (ctrl && vk == 'S') { saveScreenshotPng(); return 0; }
            if (ctrl && vk == 'M') { toggleMute(); return 0; }
            if (ctrl && vk == 'H') { toggleHud(); return 0; }
            if (vk == VK_ESCAPE && isFullscreen_) { toggleFullscreen(); return 0; }
            return 0;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP: {
            if (pointerCaptured_ && ble_.isConnected()) {
                ble_.sendKeyboardKey(static_cast<uint32_t>(wp), false, mapCtrlToCmd_);
                return 0;
            }
            return 0;
        }

        case WM_CLOSE:
            releasePointerCapture();
            if (onClose_) {
                onClose_();
            } else {
                hide();
            }
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace ipadlink::win
