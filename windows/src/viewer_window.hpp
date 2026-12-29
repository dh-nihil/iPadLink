#pragma once

#include "ble_hid_peripheral.hpp"
#include "wasapi_audio.hpp"

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace ipadlink::win {

struct ViewerStats {
    double fps = 0.0;
    double rttMs = 0.0;
    double mbps = 0.0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool portrait = false;
    std::string decoderName;
    std::string bleStatus;
};

class ViewerWindow {
public:
    using ModeSwitchCallback = std::function<void()>;
    using CloseCallback = std::function<void()>;
    using ConfigChangedCallback = std::function<void(bool alwaysOnTop, bool showHud, bool muted, float volume)>;

    ViewerWindow(BleHidPeripheral& ble, WasapiAudio& audio);
    ~ViewerWindow();

    ViewerWindow(const ViewerWindow&) = delete;
    ViewerWindow& operator=(const ViewerWindow&) = delete;

    bool create(HINSTANCE hInstance, ModeSwitchCallback onSwitchToMod1,
                CloseCallback onClose, ConfigChangedCallback onConfigChanged);
    void show(bool alwaysOnTop, bool showHud);
    void hide();
    void destroy();
    [[nodiscard]] bool isVisible() const noexcept;
    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }

    // D3D11 device shared with the Mod 2 hardware video decoder.
    [[nodiscard]] ID3D11Device* d3dDevice() const noexcept { return device_.Get(); }

    // Renders a BGRA8 texture from the decoder with aspect-ratio preservation.
    void presentTexture(ID3D11Texture2D* bgraTex, uint32_t srcWidth, uint32_t srcHeight, bool portrait);
    void updateStats(const ViewerStats& stats);

    void toggleFullscreen();
    void toggleAlwaysOnTop();
    void toggleHud();
    void toggleMute();
    void adjustVolume(float delta);
    bool saveScreenshotPng();
    void setMapCtrlToCmd(bool enable) noexcept { mapCtrlToCmd_ = enable; }

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool initD3D();
    void shutdownD3D();
    void resizeSwapChain(UINT w, UINT h);
    void releasePointerCapture();
    void capturePointer();
    void showContextMenu(POINT screenPt);
    void updateWindowTitle();
    void renderHudOverlay();

    BleHidPeripheral& ble_;
    WasapiAudio& audio_;
    ModeSwitchCallback onSwitchToMod1_;
    CloseCallback onClose_;
    ConfigChangedCallback onConfigChanged_;

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linearSampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> quadCb_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> latestFrameTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> latestFrameSrv_;
    std::mutex renderMutex_;

    uint32_t frameW_ = 0;
    uint32_t frameH_ = 0;
    bool framePortrait_ = false;
    bool allowTearing_ = false;

    bool isFullscreen_ = false;
    bool alwaysOnTop_ = false;
    bool showHud_ = true;
    bool pointerCaptured_ = false;
    bool mapCtrlToCmd_ = true;
    uint8_t mouseButtons_ = 0;
    WINDOWPLACEMENT savedPlacement_{sizeof(WINDOWPLACEMENT)};
    DWORD savedStyle_ = 0;
    ViewerStats stats_{};
    std::mutex statsMutex_;
};

}  // namespace ipadlink::win
