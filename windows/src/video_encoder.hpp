#pragma once

#include "ipadlink/protocol.hpp"

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ipadlink::win {

struct EncoderConfig {
    VideoCodec codec = VideoCodec::Hevc;
    uint32_t width = 2360;
    uint32_t height = 1640;
    uint32_t fps = 60;
    uint32_t bitrateKbps = 45000;
};

struct EncodedPacket {
    std::vector<uint8_t> data;  // Annex-B bitstream
    uint64_t ptsUs = 0;
    bool isKeyframe = false;
    bool hasConfig = false;
};

class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;

    virtual bool init(ID3D11Device* device, const EncoderConfig& cfg) = 0;
    virtual void shutdown() = 0;
    virtual bool encodeTexture(ID3D11Texture2D* bgraTex, uint64_t ptsUs, bool forceIdr,
                               std::vector<EncodedPacket>& outPackets) = 0;
    virtual bool updateBitrate(uint32_t bitrateKbps) = 0;
    [[nodiscard]] virtual const std::vector<uint8_t>& extraData() const noexcept = 0;
    [[nodiscard]] virtual std::string backendName() const = 0;
};

// Factory: tries AMD AMF (RX 9060 XT VCN 5 ultra-low-latency) first, then Media Foundation D3D11 MFT.
std::unique_ptr<IVideoEncoder> createVideoEncoder(ID3D11Device* device, const EncoderConfig& cfg);

}  // namespace ipadlink::win
