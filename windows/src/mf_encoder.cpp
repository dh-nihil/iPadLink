#include "mf_encoder.hpp"
#include "logger.hpp"

#include <mferror.h>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "mf-enc";
}

MfEncoder::~MfEncoder() {
    shutdown();
}

std::string MfEncoder::backendName() const {
    return (cfg_.codec == VideoCodec::Hevc) ? "MediaFoundation D3D11 HEVC" : "MediaFoundation D3D11 H.264";
}

void MfEncoder::shutdown() {
    if (encoder_) {
        encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    codecApi_.Reset();
    eventGen_.Reset();
    encoder_.Reset();
    dxgiMgr_.Reset();
    nv12View_.Reset();
    nv12Tex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    device_.Reset();
    extraData_.clear();
    isAsync_ = false;
}

bool MfEncoder::initVideoProcessor() {
    if (FAILED(device_.As(&videoDevice_))) {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (FAILED(ctx.As(&videoContext_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = cfg_.width;
    desc.InputHeight = cfg_.height;
    desc.OutputWidth = cfg_.width;
    desc.OutputHeight = cfg_.height;
    desc.InputFrameRate.Numerator = cfg_.fps;
    desc.InputFrameRate.Denominator = 1;
    desc.OutputFrameRate = desc.InputFrameRate;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_)) ||
        FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) {
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = cfg_.width;
    td.Height = cfg_.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &nv12Tex_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    return SUCCEEDED(videoDevice_->CreateVideoProcessorOutputView(nv12Tex_.Get(), vpEnum_.Get(), &ovd, &nv12View_));
}

bool MfEncoder::init(ID3D11Device* device, const EncoderConfig& cfg) {
    shutdown();
    if (!device) {
        return false;
    }
    device_ = device;
    cfg_ = cfg;

    if (!initVideoProcessor()) {
        IL_LOG_WARN(kTag, "Failed to initialize D3D11 BGRA->NV12 VideoProcessor.");
        shutdown();
        return false;
    }

    if (FAILED(MFCreateDXGIDeviceManager(&resetToken_, &dxgiMgr_)) ||
        FAILED(dxgiMgr_->ResetDevice(device_.Get(), resetToken_))) {
        IL_LOG_WARN(kTag, "MFCreateDXGIDeviceManager failed.");
        shutdown();
        return false;
    }

    MFT_REGISTER_TYPE_INFO outInfo{};
    outInfo.guidMajorType = MFMediaType_Video;
    outInfo.guidSubtype = (cfg.codec == VideoCodec::Hevc) ? MFVideoFormat_HEVC : MFVideoFormat_H264;

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        nullptr, &outInfo, &activates, &count);
    if (FAILED(hr) || count == 0) {
        IL_LOG_WARN(kTag, "No hardware Media Foundation encoder found for selected codec.");
        shutdown();
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&encoder_));
    for (UINT32 i = 0; i < count; ++i) {
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    if (FAILED(hr) || !encoder_) {
        IL_LOG_WARN(kTag, "Failed to activate hardware MFT encoder.");
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(encoder_->GetAttributes(&attrs)) && attrs) {
        UINT32 asyncVal = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &asyncVal)) && asyncVal != 0) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            isAsync_ = true;
            encoder_.As(&eventGen_);
        }
    }

    encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiMgr_.Get()));

    DWORD inCount = 0, outCount = 0;
    encoder_->GetStreamCount(&inCount, &outCount);
    if (inCount > 0 && outCount > 0) {
        encoder_->GetStreamIDs(1, &inputStreamId_, 1, &outputStreamId_);
    }

    encoder_.As(&codecApi_);
    if (codecApi_) {
        VARIANT v{};
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi_->SetValue(&CODECAPI_AVLowLatencyMode, &v);

        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_PeakConstrainedVBR;
        codecApi_->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

        v.ulVal = cfg.bitrateKbps * 1000u;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

        v.ulVal = (cfg.bitrateKbps * 1000u) * 5u / 4u;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &v);

        v.ulVal = 0;
        codecApi_->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);

        v.ulVal = cfg.fps * 2;
        codecApi_->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
    }

    // Configure output type first.
    Microsoft::WRL::ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, outInfo.guidSubtype);
    outType->SetUINT32(MF_MT_AVG_BITRATE, cfg.bitrateKbps * 1000u);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(encoder_->SetOutputType(outputStreamId_, outType.Get(), 0))) {
        IL_LOG_WARN(kTag, "MF encoder SetOutputType failed.");
        shutdown();
        return false;
    }

    // Configure NV12 input type.
    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(encoder_->SetInputType(inputStreamId_, inType.Get(), 0))) {
        IL_LOG_WARN(kTag, "MF encoder SetInputType failed.");
        shutdown();
        return false;
    }

    // Retrieve optional sequence header.
    Microsoft::WRL::ComPtr<IMFMediaType> curOut;
    if (SUCCEEDED(encoder_->GetOutputCurrentType(outputStreamId_, &curOut)) && curOut) {
        UINT32 blobSize = 0;
        if (SUCCEEDED(curOut->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) && blobSize > 0) {
            extraData_.resize(blobSize);
            curOut->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, extraData_.data(), blobSize, &blobSize);
        }
    }

    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    IL_LOG_INFO(kTag, backendName() + " initialized (" + std::to_string(cfg.width) + "x" +
                          std::to_string(cfg.height) + "@" + std::to_string(cfg.fps) + "fps)");
    return true;
}

bool MfEncoder::convertBgraToNv12(ID3D11Texture2D* bgraTex) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.FourCC = 0;
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(bgraTex, vpEnum_.Get(), &ivd, &inView))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inView.Get();
    return SUCCEEDED(videoContext_->VideoProcessorBlt(vp_.Get(), nv12View_.Get(), 0, 1, &stream));
}

bool MfEncoder::drainEvents(std::vector<EncodedPacket>& outPackets) {
    auto pullOutput = [&]() {
        MFT_OUTPUT_STREAM_INFO osi{};
        encoder_->GetOutputStreamInfo(outputStreamId_, &osi);
        const bool mftProvides = (osi.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = outputStreamId_;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        if (!mftProvides) {
            MFCreateSample(&sample);
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
            MFCreateMemoryBuffer(osi.cbSize ? osi.cbSize : cfg_.width * cfg_.height, &buf);
            sample->AddBuffer(buf.Get());
            odb.pSample = sample.Get();
        }
        DWORD status = 0;
        HRESULT hr = encoder_->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) {
            odb.pEvents->Release();
        }
        if (SUCCEEDED(hr) && odb.pSample) {
            Microsoft::WRL::ComPtr<IMFMediaBuffer> contig;
            if (SUCCEEDED(odb.pSample->ConvertToContiguousBuffer(&contig)) && contig) {
                BYTE* ptr = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(contig->Lock(&ptr, nullptr, &len)) && ptr && len > 0) {
                    EncodedPacket ep;
                    ep.data.assign(ptr, ptr + len);
                    contig->Unlock();
                    LONGLONG hns = 0;
                    if (SUCCEEDED(odb.pSample->GetSampleTime(&hns))) {
                        ep.ptsUs = static_cast<uint64_t>(hns / 10LL);
                    }
                    UINT32 clean = 0;
                    odb.pSample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
                    ep.isKeyframe = (clean != 0) || AnnexB::isKeyframe(cfg_.codec, ep.data);
                    auto ps = AnnexB::extractParameterSets(cfg_.codec, ep.data);
                    if (ps.hasEssential(cfg_.codec)) {
                        extraData_ = ps.toAnnexB(cfg_.codec);
                    } else if (ep.isKeyframe && !extraData_.empty()) {
                        std::vector<uint8_t> combined;
                        combined.reserve(extraData_.size() + ep.data.size());
                        combined.insert(combined.end(), extraData_.begin(), extraData_.end());
                        combined.insert(combined.end(), ep.data.begin(), ep.data.end());
                        ep.data = std::move(combined);
                        ep.hasConfig = true;
                    }
                    outPackets.push_back(std::move(ep));
                }
            }
            if (mftProvides) {
                odb.pSample->Release();
            }
            return true;
        }
        if (mftProvides && odb.pSample) {
            odb.pSample->Release();
        }
        return false;
    };

    if (!isAsync_) {
        while (pullOutput()) {}
        return true;
    }

    if (!eventGen_) {
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        Microsoft::WRL::ComPtr<IMFMediaEvent> ev;
        if (FAILED(eventGen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) || !ev) {
            break;
        }
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        if (met == METransformHaveOutput) {
            pullOutput();
        }
    }
    return true;
}

bool MfEncoder::encodeTexture(ID3D11Texture2D* bgraTex, uint64_t ptsUs, bool forceIdr,
                              std::vector<EncodedPacket>& outPackets) {
    if (!encoder_ || !bgraTex) {
        return false;
    }
    if (!convertBgraToNv12(bgraTex)) {
        return false;
    }
    if (forceIdr && codecApi_) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = 1;
        codecApi_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
    }

    Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12Tex_.Get(), 0, FALSE, &buf))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) {
        return false;
    }
    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(ptsUs * 10ULL));
    sample->SetSampleDuration(static_cast<LONGLONG>(10000000ULL / cfg_.fps));

    HRESULT hr = encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        drainEvents(outPackets);
        encoder_->ProcessInput(inputStreamId_, sample.Get(), 0);
    }
    drainEvents(outPackets);
    return true;
}

bool MfEncoder::updateBitrate(uint32_t bitrateKbps) {
    cfg_.bitrateKbps = bitrateKbps;
    if (!codecApi_) {
        return false;
    }
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = bitrateKbps * 1000u;
    codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    v.ulVal = (bitrateKbps * 1000u) * 5u / 4u;
    codecApi_->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &v);
    return true;
}

}  // namespace ipadlink::win
