#include "dxgi_capture.hpp"
#include "logger.hpp"

#include <d3dcompiler.h>
#include <d3d11_4.h>

#include <chrono>
#include <cstring>

namespace ipadlink::win {

namespace {

constexpr const char* kTag = "dxgi";

struct CursorCB {
    float posX;
    float posY;
    float sizeX;
    float sizeY;
    float screenW;
    float screenH;
    float mode;  // 0 = color, 1 = mono/masked
    float pad;
};

constexpr const char* kCursorShader = R"(
cbuffer CursorCB : register(b0) {
    float2 gPos;
    float2 gSize;
    float2 gScreen;
    float gMode;
    float gPad;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    float2 corner = float2((id & 1) ? 1.0 : 0.0, (id & 2) ? 1.0 : 0.0);
    float2 px = gPos + corner * gSize;
    float2 ndc = float2((px.x / gScreen.x) * 2.0 - 1.0, 1.0 - (px.y / gScreen.y) * 2.0);
    VSOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = corner;
    return o;
}

Texture2D gCursorTex : register(t0);
SamplerState gSamp : register(s0);

float4 PSMain(VSOut i) : SV_Target {
    return gCursorTex.Sample(gSamp, i.uv);
}
)";

uint64_t nowUs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

}  // namespace

DxgiCapture::~DxgiCapture() {
    shutdown();
}

void DxgiCapture::shutdown() {
    cursorSrv_.Reset();
    cursorTex_.Reset();
    alphaBlend_.Reset();
    pointSampler_.Reset();
    cursorCb_.Reset();
    cursorPs_.Reset();
    cursorVs_.Reset();
    desktopSrv_.Reset();
    compositedRtv_.Reset();
    compositedTex_.Reset();
    desktopCopy_.Reset();
    duplication_.Reset();
    context_.Reset();
    device_.Reset();
    rawShapeBuf_.clear();
    hasCursorShape_ = false;
    cursorVisible_ = false;
    width_ = 0;
    height_ = 0;
}

bool DxgiCapture::init(const std::wstring& targetDeviceName) {
    shutdown();

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        IL_LOG_ERROR(kTag, "CreateDXGIFactory1 failed.");
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter1> chosenAdapter;
    Microsoft::WRL::ComPtr<IDXGIOutput1> chosenOutput;
    DXGI_OUTPUT_DESC chosenDesc{};

    bool foundExact = false;
    bool foundFallback = false;

    for (UINT ai = 0;; ++ai) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        for (UINT oi = 0;; ++oi) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                continue;
            }
            Microsoft::WRL::ComPtr<IDXGIOutput1> out1;
            if (FAILED(output.As(&out1))) {
                continue;
            }
            if (!targetDeviceName.empty() && _wcsicmp(desc.DeviceName, targetDeviceName.c_str()) == 0) {
                chosenAdapter = adapter;
                chosenOutput = out1;
                chosenDesc = desc;
                foundExact = true;
                break;
            }
            if (!foundFallback) {
                chosenAdapter = adapter;
                chosenOutput = out1;
                chosenDesc = desc;
                foundFallback = true;
            }
        }
        if (foundExact) {
            break;
        }
    }

    if (!chosenOutput) {
        IL_LOG_ERROR(kTag, "No desktop DXGI output found.");
        return false;
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actualFl{};

    HRESULT hr = D3D11CreateDevice(
        chosenAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
        fls, ARRAYSIZE(fls), D3D11_SDK_VERSION, &device_, &actualFl, &context_);
    if (FAILED(hr)) {
        // Retry without video support flag just in case.
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(
            chosenAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
            fls, ARRAYSIZE(fls), D3D11_SDK_VERSION, &device_, &actualFl, &context_);
    }
    if (FAILED(hr)) {
        IL_LOG_ERROR(kTag, "D3D11CreateDevice failed for DXGI capture.");
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    hr = chosenOutput->DuplicateOutput(device_.Get(), &duplication_);
    if (FAILED(hr)) {
        IL_LOG_ERROR(kTag, "DuplicateOutput failed (HRESULT=" + std::to_string(static_cast<long>(hr)) + ")");
        return false;
    }

    desktopRect_ = chosenDesc.DesktopCoordinates;
    width_ = static_cast<uint32_t>(desktopRect_.right - desktopRect_.left);
    height_ = static_cast<uint32_t>(desktopRect_.bottom - desktopRect_.top);
    activeDeviceName_ = chosenDesc.DeviceName;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    if (FAILED(device_->CreateTexture2D(&td, nullptr, &desktopCopy_)) ||
        FAILED(device_->CreateTexture2D(&td, nullptr, &compositedTex_)) ||
        FAILED(device_->CreateShaderResourceView(desktopCopy_.Get(), nullptr, &desktopSrv_)) ||
        FAILED(device_->CreateRenderTargetView(compositedTex_.Get(), nullptr, &compositedRtv_))) {
        IL_LOG_ERROR(kTag, "Failed to allocate GPU capture textures.");
        return false;
    }

    initCursorRenderer();

    std::string narrow(activeDeviceName_.begin(), activeDeviceName_.end());
    IL_LOG_INFO(kTag, "DXGI capture initialized on " + narrow + " (" +
                          std::to_string(width_) + "x" + std::to_string(height_) + ")");
    return true;
}

bool DxgiCapture::initCursorRenderer() {
    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    if (FAILED(D3DCompile(kCursorShader, std::strlen(kCursorShader), nullptr, nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vsBlob, &errBlob))) {
        return false;
    }
    if (FAILED(D3DCompile(kCursorShader, std::strlen(kCursorShader), nullptr, nullptr, nullptr,
                          "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob))) {
        return false;
    }
    if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &cursorVs_)) ||
        FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &cursorPs_))) {
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(CursorCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cursorCb_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&sd, &pointSampler_))) {
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    return SUCCEEDED(device_->CreateBlendState(&bd, &alphaBlend_));
}

bool DxgiCapture::updateCursorShape(const DXGI_OUTDUPL_FRAME_INFO& frameInfo) {
    if (frameInfo.PointerShapeBufferSize == 0) {
        return false;
    }
    if (rawShapeBuf_.size() < frameInfo.PointerShapeBufferSize) {
        rawShapeBuf_.resize(frameInfo.PointerShapeBufferSize);
    }
    UINT req = 0;
    HRESULT hr = duplication_->GetFramePointerShape(
        static_cast<UINT>(rawShapeBuf_.size()),
        rawShapeBuf_.data(), &req, &shapeInfo_);
    if (FAILED(hr)) {
        return false;
    }

    UINT texW = shapeInfo_.Width;
    UINT texH = (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                    ? shapeInfo_.Height / 2
                    : shapeInfo_.Height;
    if (texW == 0 || texH == 0) {
        return false;
    }

    std::vector<uint32_t> rgba(static_cast<size_t>(texW) * texH, 0);
    if (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
        for (UINT y = 0; y < texH; ++y) {
            const uint32_t* src = reinterpret_cast<const uint32_t*>(rawShapeBuf_.data() + y * shapeInfo_.Pitch);
            std::memcpy(rgba.data() + y * texW, src, texW * sizeof(uint32_t));
        }
    } else if (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        for (UINT y = 0; y < texH; ++y) {
            for (UINT x = 0; x < texW; ++x) {
                const uint8_t mask = static_cast<uint8_t>(0x80u >> (x & 7));
                const uint8_t andBit = rawShapeBuf_[y * shapeInfo_.Pitch + (x >> 3)] & mask;
                const uint8_t xorBit = rawShapeBuf_[(y + texH) * shapeInfo_.Pitch + (x >> 3)] & mask;
                if (andBit == 0 && xorBit == 0) {
                    rgba[y * texW + x] = 0xFF000000u;  // Opaque black
                } else if (andBit == 0 && xorBit != 0) {
                    rgba[y * texW + x] = 0xFFFFFFFFu;  // Opaque white
                } else if (andBit != 0 && xorBit != 0) {
                    rgba[y * texW + x] = 0xCCFFFFFFu;  // Visible light I-beam fallback
                } else {
                    rgba[y * texW + x] = 0x00000000u;  // Transparent
                }
            }
        }
    } else if (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        for (UINT y = 0; y < texH; ++y) {
            const uint32_t* src = reinterpret_cast<const uint32_t*>(rawShapeBuf_.data() + y * shapeInfo_.Pitch);
            for (UINT x = 0; x < texW; ++x) {
                const uint32_t px = src[x];
                const uint8_t mask = static_cast<uint8_t>((px >> 24) & 0xFFu);
                rgba[y * texW + x] = (mask == 0) ? (px | 0xFF000000u) : 0x00000000u;
            }
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = texW;
    td.Height = texH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba.data();
    initData.SysMemPitch = texW * 4;

    cursorTex_.Reset();
    cursorSrv_.Reset();
    if (SUCCEEDED(device_->CreateTexture2D(&td, &initData, &cursorTex_)) &&
        SUCCEEDED(device_->CreateShaderResourceView(cursorTex_.Get(), nullptr, &cursorSrv_))) {
        shapeInfo_.Height = texH;
        hasCursorShape_ = true;
        return true;
    }
    return false;
}

void DxgiCapture::compositeCursor() {
    context_->CopyResource(compositedTex_.Get(), desktopCopy_.Get());
    if (!cursorVisible_ || !hasCursorShape_ || !cursorVs_ || !cursorPs_ || !cursorSrv_) {
        return;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(cursorCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    auto* cb = static_cast<CursorCB*>(mapped.pData);
    cb->posX = static_cast<float>(cursorPos_.x - shapeInfo_.HotSpot.x);
    cb->posY = static_cast<float>(cursorPos_.y - shapeInfo_.HotSpot.y);
    cb->sizeX = static_cast<float>(shapeInfo_.Width);
    cb->sizeY = static_cast<float>(shapeInfo_.Height);
    cb->screenW = static_cast<float>(width_);
    cb->screenH = static_cast<float>(height_);
    cb->mode = 0.0f;
    cb->pad = 0.0f;
    context_->Unmap(cursorCb_.Get(), 0);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(width_);
    vp.Height = static_cast<float>(height_);
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = compositedRtv_.Get();
    ID3D11ShaderResourceView* srv = cursorSrv_.Get();
    ID3D11SamplerState* samp = pointSampler_.Get();
    ID3D11Buffer* cbs = cursorCb_.Get();

    context_->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    context_->OMSetBlendState(alphaBlend_.Get(), blendFactor, 0xFFFFFFFF);
    context_->RSSetViewports(1, &vp);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(cursorVs_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &cbs);
    context_->PSSetShader(cursorPs_.Get(), nullptr, 0);
    context_->PSSetShaderResources(0, 1, &srv);
    context_->PSSetSamplers(0, 1, &samp);
    context_->Draw(4, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    context_->PSSetShaderResources(0, 1, &nullSrv);
    context_->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
    ID3D11RenderTargetView* nullRtv = nullptr;
    context_->OMSetRenderTargets(1, &nullRtv, nullptr);
}

bool DxgiCapture::acquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame, bool& outAccessLost) {
    outAccessLost = false;
    if (!duplication_) {
        outAccessLost = true;
        return false;
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    Microsoft::WRL::ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return false;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        IL_LOG_WARN(kTag, "DXGI duplication access lost; reinitialization required.");
        outAccessLost = true;
        return false;
    }
    if (FAILED(hr)) {
        return false;
    }

    bool desktopUpdated = false;
    if (frameInfo.LastPresentTime.QuadPart != 0) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> srcTex;
        if (SUCCEEDED(desktopRes.As(&srcTex))) {
            context_->CopyResource(desktopCopy_.Get(), srcTex.Get());
            desktopUpdated = true;
        }
    }

    bool cursorUpdated = false;
    if (frameInfo.LastMouseUpdateTime.QuadPart != 0) {
        cursorVisible_ = frameInfo.PointerPosition.Visible != FALSE;
        cursorPos_ = frameInfo.PointerPosition.Position;
        cursorUpdated = true;
    }
    if (frameInfo.PointerShapeBufferSize > 0) {
        updateCursorShape(frameInfo);
        cursorUpdated = true;
    }

    duplication_->ReleaseFrame();

    if (!desktopUpdated && !cursorUpdated) {
        return false;
    }

    compositeCursor();
    outFrame.texture = compositedTex_.Get();
    outFrame.width = width_;
    outFrame.height = height_;
    outFrame.ptsUs = nowUs();
    outFrame.isDirty = true;
    return true;
}

}  // namespace ipadlink::win
