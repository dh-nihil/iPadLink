#pragma once

#include "video_decoder.hpp"

#include <mfapi.h>
#include <mftransform.h>
#include <wrl/client.h>

namespace ipadlink::win {

class MfDecoder final : public IVideoDecoder {
public:
    MfDecoder() = default;
    ~MfDecoder() override;

    bool init(ID3D11Device* device, VideoCodec codec,
              uint32_t initialWidth, uint32_t initialHeight,
              std::span<const uint8_t> extraData) override;
    void shutdown() override;
    bool decodeFrame(std::span<const uint8_t> annexB, uint64_t ptsUs,
                     bool isKeyframe, DecodedFrame& outFrame) override;
    [[nodiscard]] std::string backendName() const override;

private:
    bool configureOutputType();
    bool ensureVideoProcessor(uint32_t width, uint32_t height);

    VideoCodec codec_ = VideoCodec::Hevc;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t vpWidth_ = 0;
    uint32_t vpHeight_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bgraTex_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> bgraView_;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiMgr_;
    UINT resetToken_ = 0;
    Microsoft::WRL::ComPtr<IMFTransform> decoder_;
    DWORD inputStreamId_ = 0;
    DWORD outputStreamId_ = 0;
};

}  // namespace ipadlink::win
