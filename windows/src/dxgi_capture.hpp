#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ipadlink::win {

struct CapturedFrame {
    ID3D11Texture2D* texture = nullptr;  // Owned internally (BGRA8 GPU texture with cursor composited)
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t ptsUs = 0;
    bool isDirty = false;
};

class DxgiCapture {
public:
    DxgiCapture() = default;
    ~DxgiCapture();

    DxgiCapture(const DxgiCapture&) = delete;
    DxgiCapture& operator=(const DxgiCapture&) = delete;

    // Initializes capture targeting the specified GDI device name (e.g. \\.\DISPLAY2).
    // If empty or not found, falls back to a secondary monitor or primary monitor.
    bool init(const std::wstring& targetDeviceName);
    void shutdown();

    // Captures a frame up to timeoutMs. Returns true if a new GPU texture is available.
    // On DXGI_ERROR_ACCESS_LOST, caller should call init() again.
    bool acquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame, bool& outAccessLost);

    [[nodiscard]] ID3D11Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D11DeviceContext* context() const noexcept { return context_.Get(); }
    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }
    [[nodiscard]] RECT desktopRect() const noexcept { return desktopRect_; }
    [[nodiscard]] std::wstring deviceName() const { return activeDeviceName_; }

private:
    bool initCursorRenderer();
    bool updateCursorShape(const DXGI_OUTDUPL_FRAME_INFO& frameInfo);
    void compositeCursor();

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> desktopCopy_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> compositedTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> compositedRtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> desktopSrv_;

    // GPU cursor overlay pipeline.
    Microsoft::WRL::ComPtr<ID3D11VertexShader> cursorVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> cursorPs_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cursorCb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> pointSampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> alphaBlend_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursorTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursorSrv_;

    std::vector<uint8_t> rawShapeBuf_;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shapeInfo_{};
    bool hasCursorShape_ = false;
    bool cursorVisible_ = false;
    POINT cursorPos_{};
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    RECT desktopRect_{};
    std::wstring activeDeviceName_;
};

}  // namespace ipadlink::win
