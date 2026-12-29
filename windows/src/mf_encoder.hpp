#pragma once

#include "video_encoder.hpp"

#include <mfapi.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wrl/client.h>

namespace ipadlink::win {

class MfEncoder final : public IVideoEncoder {
public:
    MfEncoder() = default;
    ~MfEncoder() override;

    bool init(ID3D11Device* device, const EncoderConfig& cfg) override;
    void shutdown() override;
    bool encodeTexture(ID3D11Texture2D* bgraTex, uint64_t ptsUs, bool forceIdr,
                       std::vector<EncodedPacket>& outPackets) override;
    bool updateBitrate(uint32_t bitrateKbps) override;
    [[nodiscard]] const std::vector<uint8_t>& extraData() const noexcept override { return extraData_; }
    [[nodiscard]] std::string backendName() const override;

private:
    bool initVideoProcessor();
    bool convertBgraToNv12(ID3D11Texture2D* bgraTex);
    bool drainEvents(std::vector<EncodedPacket>& outPackets);

    EncoderConfig cfg_{};
    std::vector<uint8_t> extraData_;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> nv12View_;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiMgr_;
    UINT resetToken_ = 0;
    Microsoft::WRL::ComPtr<IMFTransform> encoder_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> eventGen_;
    Microsoft::WRL::ComPtr<ICodecAPI> codecApi_;
    bool isAsync_ = false;
    DWORD inputStreamId_ = 0;
    DWORD outputStreamId_ = 0;
};

}  // namespace ipadlink::win
