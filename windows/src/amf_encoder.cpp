#include "amf_encoder.hpp"
#include "mf_encoder.hpp"
#include "logger.hpp"

#if IPADLINK_HAS_AMF
#include <components/VideoConverter.h>
#include <components/VideoEncoderHEVC.h>
#include <components/VideoEncoderVCE.h>
#include <core/Buffer.h>
#include <core/Surface.h>
#endif

#include <cstring>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "amf-enc";
}

AmfEncoder::~AmfEncoder() {
    shutdown();
}

std::string AmfEncoder::backendName() const {
    return (cfg_.codec == VideoCodec::Hevc) ? "AMD AMF HEVC (VCN)" : "AMD AMF H.264 (VCN)";
}

void AmfEncoder::shutdown() {
#if IPADLINK_HAS_AMF
    if (encoder_) {
        encoder_->Terminate();
        encoder_.Release();
    }
    if (converter_) {
        converter_->Terminate();
        converter_.Release();
    }
    if (context_) {
        context_->Terminate();
        context_.Release();
    }
    loader_.unload();
#endif
    extraData_.clear();
}

bool AmfEncoder::init(ID3D11Device* device, const EncoderConfig& cfg) {
    shutdown();
#if !IPADLINK_HAS_AMF
    (void)device;
    (void)cfg;
    return false;
#else
    if (!device) {
        return false;
    }
    cfg_ = cfg;

    if (!loader_.load()) {
        IL_LOG_INFO(kTag, "amfrt64.dll unavailable; will fall back to Media Foundation.");
        return false;
    }

    auto* factory = loader_.factory();
    if (factory->CreateContext(&context_) != AMF_OK || !context_) {
        IL_LOG_WARN(kTag, "AMF CreateContext failed.");
        shutdown();
        return false;
    }
    if (context_->InitDX11(device) != AMF_OK) {
        IL_LOG_WARN(kTag, "AMF InitDX11 failed.");
        shutdown();
        return false;
    }

    // Create GPU BGRA -> NV12 converter (BT.709).
    if (factory->CreateComponent(context_, AMFVideoConverter, &converter_) != AMF_OK || !converter_) {
        IL_LOG_WARN(kTag, "AMF CreateComponent(AMFVideoConverter) failed.");
        shutdown();
        return false;
    }
    converter_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, static_cast<amf_int64>(amf::AMF_SURFACE_NV12));
    converter_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_SIZE, AMFConstructSize(cfg.width, cfg.height));
    converter_->SetProperty(AMF_VIDEO_CONVERTER_COLOR_PROFILE,
                            static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    if (converter_->Init(amf::AMF_SURFACE_BGRA, cfg.width, cfg.height) != AMF_OK) {
        IL_LOG_WARN(kTag, "AMFVideoConverter Init failed.");
        shutdown();
        return false;
    }

    const int64_t targetBps = static_cast<int64_t>(cfg.bitrateKbps) * 1000LL;
    const int64_t peakBps = targetBps * 5 / 4;

    if (cfg.codec == VideoCodec::Hevc) {
        if (factory->CreateComponent(context_, AMFVideoEncoder_HEVC, &encoder_) != AMF_OK || !encoder_) {
            IL_LOG_WARN(kTag, "AMF HEVC encoder component unavailable.");
            shutdown();
            return false;
        }
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PRE_ANALYSIS_ENABLE, false);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, AMFConstructSize(cfg.width, cfg.height));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMFConstructRate(cfg.fps, 1));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, peakBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, static_cast<amf_int64>(cfg.fps * 2));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, static_cast<amf_int64>(1));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, static_cast<amf_int64>(10));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));

        if (encoder_->Init(amf::AMF_SURFACE_NV12, cfg.width, cfg.height) != AMF_OK) {
            IL_LOG_WARN(kTag, "AMF HEVC encoder Init failed.");
            shutdown();
            return false;
        }

        amf::AMFVariant var;
        if (encoder_->GetProperty(AMF_VIDEO_ENCODER_HEVC_EXTRADATA, &var) == AMF_OK &&
            var.type == amf::AMF_VARIANT_INTERFACE && var.pInterface) {
            amf::AMFBufferPtr extra(var.pInterface);
            if (extra && extra->GetNative() && extra->GetSize() > 0) {
                const auto* p = static_cast<const uint8_t*>(extra->GetNative());
                extraData_.assign(p, p + extra->GetSize());
            }
        }
    } else {
        if (factory->CreateComponent(context_, AMFVideoEncoderVCE_AVC, &encoder_) != AMF_OK || !encoder_) {
            IL_LOG_WARN(kTag, "AMF H.264 encoder component unavailable.");
            shutdown();
            return false;
        }
        encoder_->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_PROFILE_HIGH));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, false);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, AMFConstructSize(cfg.width, cfg.height));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(cfg.fps, 1));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, peakBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, static_cast<amf_int64>(cfg.fps * 2));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, static_cast<amf_int64>(cfg.fps * 2));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, static_cast<amf_int64>(10));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
        encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE,
                              static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));

        if (encoder_->Init(amf::AMF_SURFACE_NV12, cfg.width, cfg.height) != AMF_OK) {
            IL_LOG_WARN(kTag, "AMF H.264 encoder Init failed.");
            shutdown();
            return false;
        }

        amf::AMFVariant var;
        if (encoder_->GetProperty(AMF_VIDEO_ENCODER_EXTRADATA, &var) == AMF_OK &&
            var.type == amf::AMF_VARIANT_INTERFACE && var.pInterface) {
            amf::AMFBufferPtr extra(var.pInterface);
            if (extra && extra->GetNative() && extra->GetSize() > 0) {
                const auto* p = static_cast<const uint8_t*>(extra->GetNative());
                extraData_.assign(p, p + extra->GetSize());
            }
        }
    }

    IL_LOG_INFO(kTag, backendName() + " initialized (" + std::to_string(cfg.width) + "x" +
                          std::to_string(cfg.height) + "@" + std::to_string(cfg.fps) + "fps, " +
                          std::to_string(cfg.bitrateKbps) + " kbps, extradata=" +
                          std::to_string(extraData_.size()) + "B)");
    return true;
#endif
}

bool AmfEncoder::encodeTexture(ID3D11Texture2D* bgraTex, uint64_t ptsUs, bool forceIdr,
                               std::vector<EncodedPacket>& outPackets) {
#if !IPADLINK_HAS_AMF
    (void)bgraTex;
    (void)ptsUs;
    (void)forceIdr;
    (void)outPackets;
    return false;
#else
    if (!context_ || !converter_ || !encoder_ || !bgraTex) {
        return false;
    }

    amf::AMFSurfacePtr inputSurface;
    if (context_->CreateSurfaceFromDX11Native(bgraTex, &inputSurface, nullptr) != AMF_OK || !inputSurface) {
        return false;
    }
    inputSurface->SetPts(static_cast<amf_pts>(ptsUs * 10ULL));  // AMF PTS is 100ns units

    AMF_RESULT res = converter_->SubmitInput(inputSurface);
    if (res != AMF_OK && res != AMF_INPUT_FULL) {
        return false;
    }

    amf::AMFDataPtr nv12Data;
    res = converter_->QueryOutput(&nv12Data);
    if (res != AMF_OK || !nv12Data) {
        return false;
    }

    amf::AMFSurfacePtr nv12Surface(nv12Data);
    if (!nv12Surface) {
        return false;
    }
    nv12Surface->SetPts(static_cast<amf_pts>(ptsUs * 10ULL));

    if (forceIdr) {
        if (cfg_.codec == VideoCodec::Hevc) {
            nv12Surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR));
            nv12Surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
        } else {
            nv12Surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR));
            nv12Surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
            nv12Surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
        }
    }

    res = encoder_->SubmitInput(nv12Surface);
    if (res == AMF_INPUT_FULL) {
        // Drain pending output and retry once.
        amf::AMFDataPtr drain;
        while (encoder_->QueryOutput(&drain) == AMF_OK && drain) {
            amf::AMFBufferPtr buf(drain);
            if (buf && buf->GetNative() && buf->GetSize() > 0) {
                EncodedPacket ep;
                const auto* p = static_cast<const uint8_t*>(buf->GetNative());
                ep.data.assign(p, p + buf->GetSize());
                ep.ptsUs = static_cast<uint64_t>(buf->GetPts() / 10LL);
                amf_int64 outType = -1;
                if (cfg_.codec == VideoCodec::Hevc) {
                    buf->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &outType);
                    ep.isKeyframe = (outType == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR);
                } else {
                    buf->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &outType);
                    ep.isKeyframe = (outType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR);
                }
                if (ep.isKeyframe && !extraData_.empty() &&
                    !AnnexB::extractParameterSets(cfg_.codec, ep.data).hasEssential(cfg_.codec)) {
                    std::vector<uint8_t> combined;
                    combined.reserve(extraData_.size() + ep.data.size());
                    combined.insert(combined.end(), extraData_.begin(), extraData_.end());
                    combined.insert(combined.end(), ep.data.begin(), ep.data.end());
                    ep.data = std::move(combined);
                    ep.hasConfig = true;
                }
                outPackets.push_back(std::move(ep));
            }
            drain.Release();
        }
        res = encoder_->SubmitInput(nv12Surface);
    }

    if (res != AMF_OK && res != AMF_NEED_MORE_INPUT) {
        return false;
    }

    for (;;) {
        amf::AMFDataPtr outData;
        res = encoder_->QueryOutput(&outData);
        if (res == AMF_REPEAT || res == AMF_EOF || !outData) {
            break;
        }
        if (res != AMF_OK) {
            break;
        }
        amf::AMFBufferPtr buf(outData);
        if (!buf || !buf->GetNative() || buf->GetSize() == 0) {
            continue;
        }

        EncodedPacket ep;
        const auto* p = static_cast<const uint8_t*>(buf->GetNative());
        ep.data.assign(p, p + buf->GetSize());
        ep.ptsUs = static_cast<uint64_t>(buf->GetPts() / 10LL);

        amf_int64 outType = -1;
        if (cfg_.codec == VideoCodec::Hevc) {
            buf->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &outType);
            ep.isKeyframe = (outType == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR) ||
                            AnnexB::isKeyframe(cfg_.codec, ep.data);
        } else {
            buf->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &outType);
            ep.isKeyframe = (outType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR) ||
                            AnnexB::isKeyframe(cfg_.codec, ep.data);
        }

        if (ep.isKeyframe && !extraData_.empty() &&
            !AnnexB::extractParameterSets(cfg_.codec, ep.data).hasEssential(cfg_.codec)) {
            std::vector<uint8_t> combined;
            combined.reserve(extraData_.size() + ep.data.size());
            combined.insert(combined.end(), extraData_.begin(), extraData_.end());
            combined.insert(combined.end(), ep.data.begin(), ep.data.end());
            ep.data = std::move(combined);
            ep.hasConfig = true;
        }

        outPackets.push_back(std::move(ep));
    }
    return true;
#endif
}

bool AmfEncoder::updateBitrate(uint32_t bitrateKbps) {
#if !IPADLINK_HAS_AMF
    (void)bitrateKbps;
    return false;
#else
    if (!encoder_) {
        return false;
    }
    cfg_.bitrateKbps = bitrateKbps;
    const int64_t targetBps = static_cast<int64_t>(bitrateKbps) * 1000LL;
    const int64_t peakBps = targetBps * 5 / 4;
    if (cfg_.codec == VideoCodec::Hevc) {
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, targetBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, peakBps);
    } else {
        encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, targetBps);
        encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, peakBps);
    }
    return true;
#endif
}

std::unique_ptr<IVideoEncoder> createVideoEncoder(ID3D11Device* device, const EncoderConfig& cfg) {
    auto amf = std::make_unique<AmfEncoder>();
    if (amf->init(device, cfg)) {
        return amf;
    }
    IL_LOG_INFO("encoder", "Falling back to Windows Media Foundation D3D11 encoder.");
    auto mf = std::make_unique<MfEncoder>();
    if (mf->init(device, cfg)) {
        return mf;
    }
    IL_LOG_ERROR("encoder", "All hardware video encoders failed to initialize.");
    return nullptr;
}

}  // namespace ipadlink::win
