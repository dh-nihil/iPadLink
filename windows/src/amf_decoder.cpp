#include "amf_decoder.hpp"
#include "mf_decoder.hpp"
#include "logger.hpp"

#if IPADLINK_HAS_AMF
#include <components/VideoConverter.h>
#include <components/VideoDecoderUVD.h>
#include <core/Buffer.h>
#include <core/Surface.h>
#endif

#include <cstring>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "amf-dec";
}

AmfDecoder::~AmfDecoder() {
    shutdown();
}

std::string AmfDecoder::backendName() const {
    return (codec_ == VideoCodec::Hevc) ? "AMD AMF HEVC Decode (VCN)" : "AMD AMF H.264 Decode (VCN)";
}

void AmfDecoder::shutdown() {
#if IPADLINK_HAS_AMF
    if (converter_) {
        converter_->Terminate();
        converter_.Release();
    }
    if (decoder_) {
        decoder_->Terminate();
        decoder_.Release();
    }
    if (context_) {
        context_->Terminate();
        context_.Release();
    }
    loader_.unload();
#endif
    outputTex_.Reset();
    deviceCtx_.Reset();
    device_.Reset();
    convWidth_ = 0;
    convHeight_ = 0;
}

bool AmfDecoder::init(ID3D11Device* device, VideoCodec codec,
                      uint32_t initialWidth, uint32_t initialHeight,
                      std::span<const uint8_t> extraData) {
    shutdown();
#if !IPADLINK_HAS_AMF
    (void)device;
    (void)codec;
    (void)initialWidth;
    (void)initialHeight;
    (void)extraData;
    return false;
#else
    if (!device) {
        return false;
    }
    device_ = device;
    device_->GetImmediateContext(&deviceCtx_);
    codec_ = codec;
    width_ = initialWidth ? initialWidth : 1920;
    height_ = initialHeight ? initialHeight : 1080;

    if (!loader_.load()) {
        return false;
    }
    auto* factory = loader_.factory();
    if (factory->CreateContext(&context_) != AMF_OK || !context_) {
        shutdown();
        return false;
    }
    if (context_->InitDX11(device) != AMF_OK) {
        shutdown();
        return false;
    }

    const wchar_t* compId = (codec == VideoCodec::Hevc)
                                ? AMFVideoDecoderHW_H265_HEVC
                                : AMFVideoDecoderUVD_H264_AVC;
    if (factory->CreateComponent(context_, compId, &decoder_) != AMF_OK || !decoder_) {
        IL_LOG_WARN(kTag, "AMF decoder component unavailable.");
        shutdown();
        return false;
    }

    decoder_->SetProperty(AMF_VIDEO_DECODER_REORDER_MODE,
                          static_cast<amf_int64>(AMF_VIDEO_DECODER_MODE_LOW_LATENCY));
    decoder_->SetProperty(AMF_VIDEO_DECODER_LOW_LATENCY, true);
    decoder_->SetProperty(AMF_VIDEO_DECODER_ADAPTIVE_RESOLUTION_CHANGE, true);
    decoder_->SetProperty(AMF_TIMESTAMP_MODE, static_cast<amf_int64>(AMF_TS_PRESENTATION));
    decoder_->SetProperty(AMF_VIDEO_DECODER_ALLOC_SIZE, AMFConstructSize(width_, height_));

    if (!extraData.empty()) {
        amf::AMFBufferPtr extraBuf;
        if (context_->AllocBuffer(amf::AMF_MEMORY_HOST, extraData.size(), &extraBuf) == AMF_OK && extraBuf) {
            std::memcpy(extraBuf->GetNative(), extraData.data(), extraData.size());
            decoder_->SetProperty(AMF_VIDEO_DECODER_EXTRADATA, extraBuf);
        }
    }

    if (decoder_->Init(amf::AMF_SURFACE_NV12, width_, height_) != AMF_OK) {
        IL_LOG_WARN(kTag, "AMF decoder Init failed.");
        shutdown();
        return false;
    }

    IL_LOG_INFO(kTag, backendName() + " initialized (" + std::to_string(width_) + "x" +
                          std::to_string(height_) + ")");
    return true;
#endif
}

bool AmfDecoder::ensureConverter(uint32_t width, uint32_t height) {
#if !IPADLINK_HAS_AMF
    (void)width;
    (void)height;
    return false;
#else
    if (converter_ && convWidth_ == width && convHeight_ == height && outputTex_) {
        return true;
    }
    if (converter_) {
        converter_->Terminate();
        converter_.Release();
    }
    outputTex_.Reset();

    auto* factory = loader_.factory();
    if (!factory || factory->CreateComponent(context_, AMFVideoConverter, &converter_) != AMF_OK) {
        return false;
    }
    converter_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, static_cast<amf_int64>(amf::AMF_SURFACE_BGRA));
    converter_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_SIZE, AMFConstructSize(width, height));
    converter_->SetProperty(AMF_VIDEO_CONVERTER_COLOR_PROFILE,
                            static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    if (converter_->Init(amf::AMF_SURFACE_NV12, width, height) != AMF_OK) {
        converter_.Release();
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &outputTex_))) {
        return false;
    }

    convWidth_ = width;
    convHeight_ = height;
    return true;
#endif
}

bool AmfDecoder::decodeFrame(std::span<const uint8_t> annexB, uint64_t ptsUs,
                             bool /*isKeyframe*/, DecodedFrame& outFrame) {
#if !IPADLINK_HAS_AMF
    (void)annexB;
    (void)ptsUs;
    (void)outFrame;
    return false;
#else
    if (!context_ || !decoder_ || annexB.empty()) {
        return false;
    }

    amf::AMFBufferPtr inBuf;
    if (context_->AllocBuffer(amf::AMF_MEMORY_HOST, annexB.size(), &inBuf) != AMF_OK || !inBuf) {
        return false;
    }
    std::memcpy(inBuf->GetNative(), annexB.data(), annexB.size());
    inBuf->SetPts(static_cast<amf_pts>(ptsUs * 10ULL));

    AMF_RESULT res = decoder_->SubmitInput(inBuf);
    if (res == AMF_INPUT_FULL) {
        amf::AMFDataPtr discard;
        decoder_->QueryOutput(&discard);
        res = decoder_->SubmitInput(inBuf);
    }
    if (res != AMF_OK && res != AMF_NEED_MORE_INPUT) {
        return false;
    }

    amf::AMFDataPtr outData;
    res = decoder_->QueryOutput(&outData);
    if (res != AMF_OK || !outData) {
        return false;
    }

    amf::AMFSurfacePtr nv12Surface(outData);
    if (!nv12Surface) {
        return false;
    }
    auto* plane = nv12Surface->GetPlane(amf::AMF_PLANE_Y);
    const uint32_t w = plane ? static_cast<uint32_t>(plane->GetWidth()) : width_;
    const uint32_t h = plane ? static_cast<uint32_t>(plane->GetHeight()) : height_;
    if (w == 0 || h == 0 || !ensureConverter(w, h)) {
        return false;
    }

    if (converter_->SubmitInput(nv12Surface) != AMF_OK) {
        return false;
    }
    amf::AMFDataPtr bgraData;
    if (converter_->QueryOutput(&bgraData) != AMF_OK || !bgraData) {
        return false;
    }
    amf::AMFSurfacePtr bgraSurface(bgraData);
    if (!bgraSurface) {
        return false;
    }
    auto* bgraPlane = bgraSurface->GetPlaneAt(0);
    if (!bgraPlane || !bgraPlane->GetNative()) {
        return false;
    }
    auto* srcTex = static_cast<ID3D11Texture2D*>(bgraPlane->GetNative());
    deviceCtx_->CopyResource(outputTex_.Get(), srcTex);

    width_ = w;
    height_ = h;
    outFrame.bgraTex = outputTex_.Get();
    outFrame.width = w;
    outFrame.height = h;
    outFrame.ptsUs = static_cast<uint64_t>(nv12Surface->GetPts() / 10LL);
    return true;
#endif
}

std::unique_ptr<IVideoDecoder> createVideoDecoder(ID3D11Device* device, VideoCodec codec,
                                                  uint32_t width, uint32_t height,
                                                  std::span<const uint8_t> extraData) {
    auto amf = std::make_unique<AmfDecoder>();
    if (amf->init(device, codec, width, height, extraData)) {
        return amf;
    }
    IL_LOG_INFO("decoder", "Falling back to Windows Media Foundation D3D11 decoder.");
    auto mf = std::make_unique<MfDecoder>();
    if (mf->init(device, codec, width, height, extraData)) {
        return mf;
    }
    IL_LOG_ERROR("decoder", "All hardware video decoders failed to initialize.");
    return nullptr;
}

}  // namespace ipadlink::win
