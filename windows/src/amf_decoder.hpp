#pragma once

#include "video_decoder.hpp"
#include "amf_loader.hpp"

#if IPADLINK_HAS_AMF
#include <core/Context.h>
#include <components/Component.h>
#endif

#include <wrl/client.h>

namespace ipadlink::win {

class AmfDecoder final : public IVideoDecoder {
public:
    AmfDecoder() = default;
    ~AmfDecoder() override;

    bool init(ID3D11Device* device, VideoCodec codec,
              uint32_t initialWidth, uint32_t initialHeight,
              std::span<const uint8_t> extraData) override;
    void shutdown() override;
    bool decodeFrame(std::span<const uint8_t> annexB, uint64_t ptsUs,
                     bool isKeyframe, DecodedFrame& outFrame) override;
    [[nodiscard]] std::string backendName() const override;

private:
    bool ensureConverter(uint32_t width, uint32_t height);

    VideoCodec codec_ = VideoCodec::Hevc;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t convWidth_ = 0;
    uint32_t convHeight_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceCtx_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> outputTex_;

#if IPADLINK_HAS_AMF
    AmfLoader loader_;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr decoder_;
    amf::AMFComponentPtr converter_;
#endif
};

}  // namespace ipadlink::win
