#pragma once

#include "video_encoder.hpp"
#include "amf_loader.hpp"

#if IPADLINK_HAS_AMF
#include <core/Context.h>
#include <components/Component.h>
#endif

namespace ipadlink::win {

class AmfEncoder final : public IVideoEncoder {
public:
    AmfEncoder() = default;
    ~AmfEncoder() override;

    bool init(ID3D11Device* device, const EncoderConfig& cfg) override;
    void shutdown() override;
    bool encodeTexture(ID3D11Texture2D* bgraTex, uint64_t ptsUs, bool forceIdr,
                       std::vector<EncodedPacket>& outPackets) override;
    bool updateBitrate(uint32_t bitrateKbps) override;
    [[nodiscard]] const std::vector<uint8_t>& extraData() const noexcept override { return extraData_; }
    [[nodiscard]] std::string backendName() const override;

private:
    EncoderConfig cfg_{};
    std::vector<uint8_t> extraData_;
#if IPADLINK_HAS_AMF
    AmfLoader loader_;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr converter_;
    amf::AMFComponentPtr encoder_;
#endif
};

}  // namespace ipadlink::win
