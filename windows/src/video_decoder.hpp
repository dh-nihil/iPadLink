#pragma once

#include "ipadlink/protocol.hpp"

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace ipadlink::win {

struct DecodedFrame {
    ID3D11Texture2D* bgraTex = nullptr;  // Owned internally by decoder (valid until next decode)
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t ptsUs = 0;
};

class IVideoDecoder {
public:
    virtual ~IVideoDecoder() = default;

    virtual bool init(ID3D11Device* device, VideoCodec codec,
                      uint32_t initialWidth, uint32_t initialHeight,
                      std::span<const uint8_t> extraData) = 0;
    virtual void shutdown() = 0;
    virtual bool decodeFrame(std::span<const uint8_t> annexB, uint64_t ptsUs,
                             bool isKeyframe, DecodedFrame& outFrame) = 0;
    [[nodiscard]] virtual std::string backendName() const = 0;
};

// Factory: tries AMD AMF hardware decoder first, then Windows Media Foundation D3D11 decoder.
std::unique_ptr<IVideoDecoder> createVideoDecoder(ID3D11Device* device, VideoCodec codec,
                                                  uint32_t width, uint32_t height,
                                                  std::span<const uint8_t> extraData);

}  // namespace ipadlink::win
