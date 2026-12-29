#include "mf_decoder.hpp"
#include "logger.hpp"

#include <mferror.h>

#include <cstring>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "mf-dec";
}

MfDecoder::~MfDecoder() {
    shutdown();
}

std::string MfDecoder::backendName() const {
    return (codec_ == VideoCodec::Hevc) ? "MediaFoundation D3D11 HEVC Decode" : "MediaFoundation D3D11 H.264 Decode";
}

void MfDecoder::shutdown() {
    if (decoder_) {
        decoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    decoder_.Reset();
    dxgiMgr_.Reset();
    bgraView_.Reset();
    bgraTex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    device_.Reset();
    vpWidth_ = 0;
    vpHeight_ = 0;
}

bool MfDecoder::configureOutputType() {
    for (DWORD i = 0;; ++i) {
        Microsoft::WRL::ComPtr<IMFMediaType> type;
        HRESULT hr = decoder_->GetOutputAvailableType(outputStreamId_, i, &type);
        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) {
            break;
        }
        GUID sub{};
        if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
            if (SUCCEEDED(decoder_->SetOutputType(outputStreamId_, type.Get(), 0))) {
                UINT32 w = 0, h = 0;
                if (SUCCEEDED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
                    width_ = w;
                    height_ = h;
                }
                return true;
            }
        }
    }
    return false;
}

bool MfDecoder::ensureVideoProcessor(uint32_t width, uint32_t height) {
    if (vp_ && vpWidth_ == width && vpHeight_ == height && bgraTex_) {
        return true;
    }
    bgraView_.Reset();
    bgraTex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();

    if (!videoDevice_) {
        if (FAILED(device_.As(&videoDevice_))) {
            return false;
        }
    }
    if (!videoContext_) {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
        device_->GetImmediateContext(&ctx);
        if (FAILED(ctx.As(&videoContext_))) {
            return false;
        }
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = width;
    desc.InputHeight = height;
    desc.OutputWidth = width;
    desc.OutputHeight = height;
    desc.InputFrameRate = {60, 1};
    desc.OutputFrameRate = {60, 1};
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_)) ||
        FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) {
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
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &bgraTex_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(bgraTex_.Get(), vpEnum_.Get(), &ovd, &bgraView_))) {
        return false;
    }

    vpWidth_ = width;
    vpHeight_ = height;
    return true;
}

bool MfDecoder::init(ID3D11Device* device, VideoCodec codec,
                     uint32_t initialWidth, uint32_t initialHeight,
                     std::span<const uint8_t> /*extraData*/) {
    shutdown();
    if (!device) {
        return false;
    }
    device_ = device;
    codec_ = codec;
    width_ = initialWidth ? initialWidth : 1920;
    height_ = initialHeight ? initialHeight : 1080;

    if (FAILED(MFCreateDXGIDeviceManager(&resetToken_, &dxgiMgr_)) ||
        FAILED(dxgiMgr_->ResetDevice(device_.Get(), resetToken_))) {
        shutdown();
        return false;
    }

    MFT_REGISTER_TYPE_INFO inInfo{};
    inInfo.guidMajorType = MFMediaType_Video;
    inInfo.guidSubtype = (codec == VideoCodec::Hevc) ? MFVideoFormat_HEVC : MFVideoFormat_H264;

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo, nullptr, &activates, &count);
    if (FAILED(hr) || count == 0) {
        IL_LOG_WARN(kTag, "No Media Foundation decoder found for codec.");
        shutdown();
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&decoder_));
    for (UINT32 i = 0; i < count; ++i) {
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    if (FAILED(hr) || !decoder_) {
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(decoder_->GetAttributes(&attrs)) && attrs) {
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }

    decoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiMgr_.Get()));

    DWORD inCount = 0, outCount = 0;
    decoder_->GetStreamCount(&inCount, &outCount);
    if (inCount > 0 && outCount > 0) {
        decoder_->GetStreamIDs(1, &inputStreamId_, 1, &outputStreamId_);
    }

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, inInfo.guidSubtype);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width_, height_);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, 60, 1);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    if (FAILED(decoder_->SetInputType(inputStreamId_, inType.Get(), 0))) {
        IL_LOG_WARN(kTag, "MF decoder SetInputType failed.");
        shutdown();
        return false;
    }

    configureOutputType();
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    IL_LOG_INFO(kTag, backendName() + " initialized (" + std::to_string(width_) + "x" +
                          std::to_string(height_) + ")");
    return true;
}

bool MfDecoder::decodeFrame(std::span<const uint8_t> annexB, uint64_t ptsUs,
                            bool /*isKeyframe*/, DecodedFrame& outFrame) {
    if (!decoder_ || annexB.empty()) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMFMediaBuffer> inBuf;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(annexB.size()), &inBuf))) {
        return false;
    }
    BYTE* dst = nullptr;
    if (FAILED(inBuf->Lock(&dst, nullptr, nullptr))) {
        return false;
    }
    std::memcpy(dst, annexB.data(), annexB.size());
    inBuf->Unlock();
    inBuf->SetCurrentLength(static_cast<DWORD>(annexB.size()));

    Microsoft::WRL::ComPtr<IMFSample> inSample;
    MFCreateSample(&inSample);
    inSample->AddBuffer(inBuf.Get());
    inSample->SetSampleTime(static_cast<LONGLONG>(ptsUs * 10ULL));

    decoder_->ProcessInput(inputStreamId_, inSample.Get(), 0);

    for (int attempt = 0; attempt < 2; ++attempt) {
        MFT_OUTPUT_STREAM_INFO osi{};
        decoder_->GetOutputStreamInfo(outputStreamId_, &osi);
        const bool mftProvides = (osi.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = outputStreamId_;
        Microsoft::WRL::ComPtr<IMFSample> outSample;
        if (!mftProvides) {
            MFCreateSample(&outSample);
            Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuf;
            MFCreateMemoryBuffer(osi.cbSize ? osi.cbSize : width_ * height_ * 3 / 2, &outBuf);
            outSample->AddBuffer(outBuf.Get());
            odb.pSample = outSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = decoder_->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) {
            odb.pEvents->Release();
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            configureOutputType();
            continue;
        }
        if (FAILED(hr) || !odb.pSample) {
            if (mftProvides && odb.pSample) {
                odb.pSample->Release();
            }
            return false;
        }

        Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuf;
        if (SUCCEEDED(odb.pSample->GetBufferByIndex(0, &outBuf)) && outBuf) {
            Microsoft::WRL::ComPtr<IMFDXGIBuffer> dxgiBuf;
            if (SUCCEEDED(outBuf.As(&dxgiBuf)) && dxgiBuf) {
                Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex;
                UINT subIdx = 0;
                if (SUCCEEDED(dxgiBuf->GetResource(IID_PPV_ARGS(&nv12Tex))) && nv12Tex) {
                    dxgiBuf->GetSubresourceIndex(&subIdx);
                    D3D11_TEXTURE2D_DESC nd{};
                    nv12Tex->GetDesc(&nd);
                    if (ensureVideoProcessor(width_ ? width_ : nd.Width, height_ ? height_ : nd.Height)) {
                        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
                        ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
                        ivd.Texture2D.ArraySlice = subIdx;
                        Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> inView;
                        if (SUCCEEDED(videoDevice_->CreateVideoProcessorInputView(
                                nv12Tex.Get(), vpEnum_.Get(), &ivd, &inView))) {
                            D3D11_VIDEO_PROCESSOR_STREAM stream{};
                            stream.Enable = TRUE;
                            stream.pInputSurface = inView.Get();
                            videoContext_->VideoProcessorBlt(vp_.Get(), bgraView_.Get(), 0, 1, &stream);
                            outFrame.bgraTex = bgraTex_.Get();
                            outFrame.width = vpWidth_;
                            outFrame.height = vpHeight_;
                            outFrame.ptsUs = ptsUs;
                            if (mftProvides) {
                                odb.pSample->Release();
                            }
                            return true;
                        }
                    }
                }
            }
        }
        if (mftProvides && odb.pSample) {
            odb.pSample->Release();
        }
        return false;
    }
    return false;
}

}  // namespace ipadlink::win
