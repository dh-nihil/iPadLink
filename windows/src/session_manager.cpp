#include "session_manager.hpp"
#include "logger.hpp"
#include "video_decoder.hpp"
#include "video_encoder.hpp"

#include <chrono>
#include <cstring>

namespace ipadlink::win {

namespace {

constexpr const char* kTag = "session";

uint64_t nowUs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

bool sendControlPacket(SOCKET sock, std::mutex& sendMtx, PacketType type, uint16_t flags,
                       uint32_t seq, std::span<const uint8_t> payload) {
    auto bytes = serializePacket(type, flags, seq, payload);
    std::lock_guard<std::mutex> lock(sendMtx);
    return UsbmuxClient::sendAll(sock, bytes);
}

}  // namespace

SessionManager::SessionManager(HINSTANCE hInstance)
    : hInstance_(hInstance),
      config_(loadConfig()),
      viewer_(ble_, audio_) {}

SessionManager::~SessionManager() {
    stop();
}

void SessionManager::start(StatusCallback onStatus) {
    if (appRunning_.exchange(true)) {
        return;
    }
    statusCallback_ = std::move(onStatus);
    input_.init();
    input_.setInputMode(config_.inputMode);
    input_.setSqueezeAction(config_.squeezeAction);
    audio_.setVolume(config_.volume);
    audio_.setMuted(config_.muted);
    viewer_.setMapCtrlToCmd(config_.mapCtrlToCmd);

    viewer_.create(
        hInstance_,
        [this]() { switchToMode(ActiveMode::WinToIpad); },
        [this]() {
            viewer_.hide();
            switchToMode(ActiveMode::Idle);
        },
        [this](bool top, bool hud, bool muted, float vol) {
            {
                std::lock_guard<std::mutex> lock(cfgMutex_);
                config_.alwaysOnTop = top;
                config_.showHud = hud;
                config_.muted = muted;
                config_.volume = vol;
                saveConfig(config_);
            }
            settingsDirty_.store(true);
        });

    const auto vddStatus = ParsecVdd::queryStatus();
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_.vddInstalled = (vddStatus == VddDeviceStatus::Ok);
        status_.statusText = "Waiting for iPad USB connection...";
    }

    usbmux_.start([this](const std::vector<UsbDeviceInfo>& devs) {
        {
            std::lock_guard<std::mutex> lock(statusMutex_);
            status_.usbmuxReachable = usbmux_.isServiceReachable();
            status_.ipadAttached = !devs.empty();
        }
        publishStatus();
    });

    switchToMode(ActiveMode::WinToIpad);
}

void SessionManager::stop() {
    if (!appRunning_.exchange(false)) {
        return;
    }
    stopActiveWorker();
    audio_.stop();
    ble_.stop();
    vdd_.close();
    viewer_.destroy();
    input_.shutdown();
    usbmux_.stop();
}

AppConfig SessionManager::config() const {
    std::lock_guard<std::mutex> lock(cfgMutex_);
    return config_;
}

SessionStatus SessionManager::status() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    SessionStatus s = status_;
    s.usbmuxReachable = usbmux_.isServiceReachable();
    s.ipadAttached = usbmux_.primaryUsbDevice().has_value();
    s.bleStatus = ble_.statusText();
    s.eraserActive = input_.isEraserToggled();
    return s;
}

void SessionManager::publishStatus() {
    if (statusCallback_) {
        statusCallback_(status());
    }
}

void SessionManager::applyConfig(const AppConfig& newConfig) {
    bool needsReconfig = false;
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        needsReconfig = (newConfig.qualityPreset != config_.qualityPreset) ||
                        (newConfig.codec != config_.codec) ||
                        (newConfig.orientationLock != config_.orientationLock);
        config_ = newConfig;
        saveConfig(config_);
    }

    input_.setInputMode(newConfig.inputMode);
    input_.setSqueezeAction(newConfig.squeezeAction);
    audio_.setVolume(newConfig.volume);
    audio_.setMuted(newConfig.muted);
    viewer_.setMapCtrlToCmd(newConfig.mapCtrlToCmd);

    settingsDirty_.store(true);
    if (needsReconfig) {
        vddReconfigDirty_.store(true);
    }
    publishStatus();
}

void SessionManager::stopActiveWorker() {
    workerStop_.store(true);
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    vdd_.removeDisplay();
    audio_.stop();
    ble_.stop();
    workerStop_.store(false);
}

void SessionManager::switchToMode(ActiveMode mode) {
    IL_LOG_INFO(kTag, std::string("Switching mode -> ") +
                          (mode == ActiveMode::WinToIpad ? "Win->iPad" :
                           mode == ActiveMode::IpadToWin ? "iPad->Win" : "Idle"));

    stopActiveWorker();
    desiredMode_.store(mode);

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_.mode = mode;
        status_.connected = false;
        status_.vddActive = false;
        status_.fps = 0.0;
        status_.mbps = 0.0;
        status_.rttMs = 0.0;
        status_.encoderOrDecoderName.clear();
    }

    if (mode == ActiveMode::WinToIpad) {
        viewer_.hide();
        workerThread_ = std::thread([this]() { runWinToIpadLoop(); });
    } else if (mode == ActiveMode::IpadToWin) {
        const auto cfg = config();
        audio_.start(48000, 2);
        ble_.start();
        viewer_.show(cfg.alwaysOnTop, cfg.showHud);
        workerThread_ = std::thread([this]() { runIpadToWinLoop(); });
    } else {
        viewer_.hide();
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_.statusText = "Idle";
    }
    publishStatus();
}

void SessionManager::sendSettingsToIpad(SOCKET sock) {
    const auto payload = serialize(config().toSyncPayload());
    auto pkt = serializePacket(PacketType::SettingsSync, FlagNone, seq_.fetch_add(1), payload);
    UsbmuxClient::sendAll(sock, pkt);
}

void SessionManager::runWinToIpadLoop() {
    while (appRunning_.load() && !workerStop_.load() && desiredMode_.load() == ActiveMode::WinToIpad) {
        auto dev = usbmux_.primaryUsbDevice();
        if (!dev) {
            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.connected = false;
                status_.statusText = usbmux_.isServiceReachable()
                                         ? "iPad USB kablosu bekleniyor..."
                                         : "Apple Devices / usbmuxd bulunamadı";
            }
            publishStatus();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        SOCKET sock = usbmux_.connectPort(dev->deviceId, kPortWinToIpad, 1500);
        if (sock == INVALID_SOCKET) {
            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.connected = false;
                status_.statusText = "iPad'de iPadLink uygulamasını açın...";
            }
            publishStatus();
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            continue;
        }

        IL_LOG_INFO(kTag, "Mod 1 USB tunnel connected on port 28490.");
        std::mutex sendMtx;

        // Exchange Hello.
        HelloPayload hostHello;
        hostHello.role = EndpointRole::WindowsHost;
        hostHello.preferredCodec = config().codec;
        hostHello.refreshHz = 60;
        hostHello.supportsHevc = 1;
        hostHello.deviceName = "iPadLink Windows";
        sendControlPacket(sock, sendMtx, PacketType::Hello, FlagNone, seq_.fetch_add(1), serialize(hostHello));
        sendSettingsToIpad(sock);

        // Wait briefly for iPad Hello carrying native resolution.
        uint32_t ipadNativeW = 2360;
        uint32_t ipadNativeH = 1640;
        uint8_t ipadSupportsHevc = 1;
        FrameStreamParser parser;
        std::vector<uint8_t> recvBuf(65536);
        std::vector<Packet> packets;

        const auto helloDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
        while (std::chrono::steady_clock::now() < helloDeadline && !workerStop_.load()) {
            int n = UsbmuxClient::recvSome(sock, recvBuf);
            if (n < 0) break;
            if (n == 0) continue;
            packets.clear();
            if (parser.push(std::span<const uint8_t>(recvBuf.data(), static_cast<size_t>(n)), packets) !=
                FrameStreamParser::Status::Ok) {
                break;
            }
            bool gotHello = false;
            for (const auto& pkt : packets) {
                if (pkt.header.type == PacketType::Hello) {
                    HelloPayload h;
                    if (deserialize(pkt.payload, h) && h.nativeWidth >= 640 && h.nativeHeight >= 480) {
                        ipadNativeW = h.nativeWidth;
                        ipadNativeH = h.nativeHeight;
                        ipadSupportsHevc = h.supportsHevc;
                        gotHello = true;
                        IL_LOG_INFO(kTag, "iPad reported native display " + std::to_string(ipadNativeW) +
                                              "x" + std::to_string(ipadNativeH) + " (" + h.deviceName + ")");
                    }
                }
            }
            if (gotHello) break;
        }

        // Bring up Parsec VDD virtual monitor (graceful fallback to existing monitor if unavailable).
        auto cfg = config();
        uint32_t targetW = cfg.maxWidthForPreset(ipadNativeW);
        uint32_t targetH = cfg.maxHeightForPreset(ipadNativeH);
        bool usingVdd = vdd_.addDisplay(targetW, targetH, 60, cfg.orientationLock);
        std::wstring captureDevName;
        if (usingVdd) {
            const auto vi = vdd_.info();
            captureDevName = vi.deviceName;
            input_.setTargetMonitorRect(vi.rect);
        }

        DxgiCapture capture;
        if (!capture.init(captureDevName)) {
            IL_LOG_ERROR(kTag, "DXGI capture initialization failed.");
            UsbmuxClient::closeSocket(sock);
            vdd_.removeDisplay();
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            continue;
        }
        if (!usingVdd) {
            input_.setTargetMonitorRect(capture.desktopRect());
        }

        // Pick codec (honor iPad HEVC capability).
        VideoCodec activeCodec = (cfg.codec == VideoCodec::Hevc && ipadSupportsHevc) ? VideoCodec::Hevc : VideoCodec::H264;
        EncoderConfig encCfg{activeCodec, capture.width(), capture.height(), 60, cfg.targetBitrateKbps()};
        auto encoder = createVideoEncoder(capture.device(), encCfg);
        if (!encoder) {
            UsbmuxClient::closeSocket(sock);
            capture.shutdown();
            vdd_.removeDisplay();
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            continue;
        }

        auto sendVideoConfig = [&]() {
            VideoConfigPayload vc;
            vc.codec = encCfg.codec;
            vc.fps = static_cast<uint16_t>(encCfg.fps);
            vc.width = encCfg.width;
            vc.height = encCfg.height;
            vc.extraData = encoder->extraData();
            sendControlPacket(sock, sendMtx, PacketType::VideoConfig,
                              encCfg.codec == VideoCodec::Hevc ? FlagCodecHevc : FlagCodecH264,
                              seq_.fetch_add(1), serialize(vc));
        };
        sendVideoConfig();

        {
            std::lock_guard<std::mutex> lock(statusMutex_);
            status_.connected = true;
            status_.vddActive = usingVdd;
            status_.width = encCfg.width;
            status_.height = encCfg.height;
            status_.encoderOrDecoderName = encoder->backendName();
            status_.statusText = usingVdd ? "Bağlı — Sanal Monitör Aktif" : "Bağlı — Ekran Yansıtma (VDD Yok)";
        }
        publishStatus();

        // Dedicated receiver thread for Apple Pencil, touch, IDR requests, settings sync, and pong.
        std::atomic<bool> connAlive{true};
        std::atomic<double> rttMs{0.0};
        std::thread recvThread([&]() {
            FrameStreamParser rParser;
            std::vector<uint8_t> rBuf(65536);
            std::vector<Packet> rPkts;
            while (connAlive.load() && !workerStop_.load()) {
                int n = UsbmuxClient::recvSome(sock, rBuf);
                if (n < 0) {
                    connAlive.store(false);
                    break;
                }
                if (n == 0) continue;
                rPkts.clear();
                if (rParser.push(std::span<const uint8_t>(rBuf.data(), static_cast<size_t>(n)), rPkts) !=
                    FrameStreamParser::Status::Ok) {
                    connAlive.store(false);
                    break;
                }
                for (const auto& pkt : rPkts) {
                    switch (pkt.header.type) {
                        case PacketType::InputPen: {
                            InputPenPayload p;
                            if (deserialize(pkt.payload, p)) input_.injectPen(p);
                            break;
                        }
                        case PacketType::InputTouch: {
                            InputTouchPayload p;
                            if (deserialize(pkt.payload, p)) input_.injectTouch(p);
                            break;
                        }
                        case PacketType::InputPencilAction: {
                            InputPencilActionPayload p;
                            if (deserialize(pkt.payload, p)) input_.injectPencilAction(p);
                            break;
                        }
                        case PacketType::RequestIdr:
                            forceIdr_.store(true);
                            break;
                        case PacketType::Ping: {
                            PingPongPayload pp;
                            if (deserialize(pkt.payload, pp)) {
                                sendControlPacket(sock, sendMtx, PacketType::Pong, FlagNone,
                                                  seq_.fetch_add(1), serialize(pp));
                            }
                            break;
                        }
                        case PacketType::Pong: {
                            PingPongPayload pp;
                            if (deserialize(pkt.payload, pp)) {
                                const uint64_t now = nowUs();
                                if (now >= pp.timestampUs) {
                                    rttMs.store(static_cast<double>(now - pp.timestampUs) / 1000.0);
                                }
                            }
                            break;
                        }
                        case PacketType::SettingsSync: {
                            SettingsSyncPayload sp;
                            if (deserialize(pkt.payload, sp)) {
                                AppConfig updated = config();
                                updated.inputMode = sp.inputMode;
                                updated.orientationLock = sp.orientationLock;
                                updated.pencilOnlyLock = sp.pencilOnlyLock != 0;
                                updated.showHud = sp.showHud != 0;
                                applyConfig(updated);
                            }
                            break;
                        }
                        default:
                            break;
                    }
                }
            }
        });

        // Main capture + encode + bounded-send loop (never accumulates stale frames!).
        forceIdr_.store(true);
        uint64_t statStartUs = nowUs();
        uint64_t lastPingUs = statStartUs;
        uint32_t frameCounter = 0;
        uint64_t byteCounter = 0;
        std::vector<EncodedPacket> encoded;

        while (connAlive.load() && appRunning_.load() && !workerStop_.load() &&
               desiredMode_.load() == ActiveMode::WinToIpad) {
            if (settingsDirty_.exchange(false)) {
                sendSettingsToIpad(sock);
                encoder->updateBitrate(config().targetBitrateKbps());
            }
            if (vddReconfigDirty_.exchange(false)) {
                // Break inner loop to cleanly reconfigure resolution/codec/orientation.
                break;
            }

            CapturedFrame capFrame{};
            bool accessLost = false;
            const bool gotFrame = capture.acquireFrame(16, capFrame, accessLost);
            if (accessLost) {
                if (!capture.init(captureDevName)) {
                    break;
                }
                if (!usingVdd) {
                    input_.setTargetMonitorRect(capture.desktopRect());
                }
                encCfg.width = capture.width();
                encCfg.height = capture.height();
                encoder = createVideoEncoder(capture.device(), encCfg);
                if (!encoder) break;
                sendVideoConfig();
                forceIdr_.store(true);
                continue;
            }

            const uint64_t tNow = nowUs();
            if (tNow - lastPingUs >= 1000000ULL) {
                lastPingUs = tNow;
                PingPongPayload ping{tNow};
                if (!sendControlPacket(sock, sendMtx, PacketType::Ping, FlagNone,
                                       seq_.fetch_add(1), serialize(ping))) {
                    connAlive.store(false);
                    break;
                }
            }

            if (gotFrame && capFrame.texture) {
                encoded.clear();
                const bool needIdr = forceIdr_.exchange(false);
                if (encoder->encodeTexture(capFrame.texture, capFrame.ptsUs, needIdr, encoded)) {
                    for (const auto& ep : encoded) {
                        uint16_t flags = (encCfg.codec == VideoCodec::Hevc) ? FlagCodecHevc : FlagCodecH264;
                        if (ep.isKeyframe) flags |= FlagKeyframe;
                        if (ep.hasConfig) flags |= FlagConfigIncluded;
                        if (encCfg.height > encCfg.width) flags |= FlagPortrait;

                        VideoFrameHeader fh;
                        fh.ptsUs = ep.ptsUs;
                        fh.width = encCfg.width;
                        fh.height = encCfg.height;
                        fh.codec = encCfg.codec;
                        fh.orientation = (encCfg.height > encCfg.width) ? 1 : 0;

                        auto pktBytes = serializeVideoFramePacket(flags, seq_.fetch_add(1), fh, ep.data);
                        std::lock_guard<std::mutex> lock(sendMtx);
                        if (!UsbmuxClient::sendAll(sock, pktBytes)) {
                            connAlive.store(false);
                            break;
                        }
                        byteCounter += pktBytes.size();
                        ++frameCounter;
                    }
                }
            }

            if (tNow - statStartUs >= 1000000ULL) {
                const double secs = static_cast<double>(tNow - statStartUs) / 1e6;
                {
                    std::lock_guard<std::mutex> lock(statusMutex_);
                    status_.fps = static_cast<double>(frameCounter) / secs;
                    status_.mbps = (static_cast<double>(byteCounter) * 8.0) / (secs * 1e6);
                    status_.rttMs = rttMs.load();
                }
                publishStatus();
                statStartUs = tNow;
                frameCounter = 0;
                byteCounter = 0;
            }
        }

        connAlive.store(false);
        UsbmuxClient::closeSocket(sock);
        if (recvThread.joinable()) {
            recvThread.join();
        }
        encoder.reset();
        capture.shutdown();
        vdd_.removeDisplay();
    }
}

void SessionManager::runIpadToWinLoop() {
    while (appRunning_.load() && !workerStop_.load() && desiredMode_.load() == ActiveMode::IpadToWin) {
        auto dev = usbmux_.primaryUsbDevice();
        if (!dev) {
            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.connected = false;
                status_.statusText = "iPad USB kablosu bekleniyor...";
            }
            publishStatus();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        SOCKET sock = usbmux_.connectPort(dev->deviceId, kPortIpadToWin, 1500);
        if (sock == INVALID_SOCKET) {
            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.connected = false;
                status_.statusText = "iPad'de 'Ekranı Windows'a Aktar' yayınını başlatın...";
            }
            publishStatus();
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            continue;
        }

        IL_LOG_INFO(kTag, "Mod 2 USB tunnel connected on port 28491 (ReplayKit Broadcast).");
        std::mutex sendMtx;
        std::unique_ptr<IVideoDecoder> decoder;
        VideoCodec decCodec = VideoCodec::Hevc;
        uint32_t decW = 0, decH = 0;
        std::vector<uint8_t> cachedExtraData;

        {
            std::lock_guard<std::mutex> lock(statusMutex_);
            status_.connected = true;
            status_.statusText = "Bağlı — iPad Ekranı Alınıyor";
        }
        publishStatus();

        // Request an immediate IDR from ReplayKit encoder.
        sendControlPacket(sock, sendMtx, PacketType::RequestIdr, FlagNone, seq_.fetch_add(1), {});

        FrameStreamParser parser;
        std::vector<uint8_t> recvBuf(256 * 1024);
        std::vector<Packet> packets;

        uint64_t statStartUs = nowUs();
        uint64_t lastPingUs = statStartUs;
        uint32_t frameCounter = 0;
        uint64_t byteCounter = 0;
        double rttMs = 0.0;
        bool alive = true;

        while (alive && appRunning_.load() && !workerStop_.load() &&
               desiredMode_.load() == ActiveMode::IpadToWin) {
            const uint64_t tNow = nowUs();
            if (tNow - lastPingUs >= 1000000ULL) {
                lastPingUs = tNow;
                PingPongPayload ping{tNow};
                if (!sendControlPacket(sock, sendMtx, PacketType::Ping, FlagNone,
                                       seq_.fetch_add(1), serialize(ping))) {
                    alive = false;
                    break;
                }
            }

            int n = UsbmuxClient::recvSome(sock, recvBuf);
            if (n < 0) {
                alive = false;
                break;
            }
            if (n == 0) {
                continue;
            }
            byteCounter += static_cast<uint64_t>(n);
            packets.clear();
            if (parser.push(std::span<const uint8_t>(recvBuf.data(), static_cast<size_t>(n)), packets) !=
                FrameStreamParser::Status::Ok) {
                alive = false;
                break;
            }

            for (const auto& pkt : packets) {
                switch (pkt.header.type) {
                    case PacketType::VideoConfig: {
                        VideoConfigPayload vc;
                        if (deserialize(pkt.payload, vc)) {
                            decCodec = vc.codec;
                            decW = vc.width;
                            decH = vc.height;
                            cachedExtraData = vc.extraData;
                            decoder = createVideoDecoder(viewer_.d3dDevice(), decCodec, decW, decH, cachedExtraData);
                        }
                        break;
                    }
                    case PacketType::VideoFrame: {
                        if (pkt.payload.size() <= VideoFrameHeader::kSerializedSize) {
                            break;
                        }
                        VideoFrameHeader fh;
                        if (!deserialize(pkt.payload, fh)) {
                            break;
                        }
                        std::span<const uint8_t> bitstream(
                            pkt.payload.data() + VideoFrameHeader::kSerializedSize,
                            pkt.payload.size() - VideoFrameHeader::kSerializedSize);
                        const bool isKey = (pkt.header.flags & FlagKeyframe) != 0;
                        const bool portrait = (fh.orientation == 1) || (fh.height > fh.width);

                        // Recreate decoder on codec or resolution change (e.g., iPad rotation).
                        if (!decoder || fh.codec != decCodec || fh.width != decW || fh.height != decH) {
                            decCodec = fh.codec;
                            decW = fh.width;
                            decH = fh.height;
                            auto ps = AnnexB::extractParameterSets(decCodec, bitstream);
                            if (ps.hasEssential(decCodec)) {
                                cachedExtraData = ps.toAnnexB(decCodec);
                            }
                            decoder = createVideoDecoder(viewer_.d3dDevice(), decCodec, decW, decH, cachedExtraData);
                            if (!decoder) {
                                sendControlPacket(sock, sendMtx, PacketType::RequestIdr, FlagNone, seq_.fetch_add(1), {});
                                break;
                            }
                        }

                        DecodedFrame df{};
                        if (decoder->decodeFrame(bitstream, fh.ptsUs, isKey, df) && df.bgraTex) {
                            viewer_.presentTexture(df.bgraTex, df.width, df.height, portrait);
                            ++frameCounter;
                        }
                        break;
                    }
                    case PacketType::AudioFrame: {
                        if (pkt.payload.size() <= AudioFrameHeader::kSerializedSize) {
                            break;
                        }
                        AudioFrameHeader ah;
                        if (deserialize(pkt.payload, ah)) {
                            std::span<const uint8_t> pcm(
                                pkt.payload.data() + AudioFrameHeader::kSerializedSize,
                                pkt.payload.size() - AudioFrameHeader::kSerializedSize);
                            audio_.pushPcm16(pcm, ah.sampleRate, ah.channels);
                        }
                        break;
                    }
                    case PacketType::Ping: {
                        PingPongPayload pp;
                        if (deserialize(pkt.payload, pp)) {
                            sendControlPacket(sock, sendMtx, PacketType::Pong, FlagNone,
                                              seq_.fetch_add(1), serialize(pp));
                        }
                        break;
                    }
                    case PacketType::Pong: {
                        PingPongPayload pp;
                        if (deserialize(pkt.payload, pp)) {
                            const uint64_t now = nowUs();
                            if (now >= pp.timestampUs) {
                                rttMs = static_cast<double>(now - pp.timestampUs) / 1000.0;
                            }
                        }
                        break;
                    }
                    default:
                        break;
                }
            }

            if (tNow - statStartUs >= 1000000ULL) {
                const double secs = static_cast<double>(tNow - statStartUs) / 1e6;
                const double fps = static_cast<double>(frameCounter) / secs;
                const double mbps = (static_cast<double>(byteCounter) * 8.0) / (secs * 1e6);
                std::string decName = decoder ? decoder->backendName() : "";

                ViewerStats vs;
                vs.fps = fps;
                vs.rttMs = rttMs;
                vs.mbps = mbps;
                vs.width = decW;
                vs.height = decH;
                vs.portrait = (decH > decW);
                vs.decoderName = decName;
                vs.bleStatus = ble_.statusText();
                viewer_.updateStats(vs);

                {
                    std::lock_guard<std::mutex> lock(statusMutex_);
                    status_.fps = fps;
                    status_.rttMs = rttMs;
                    status_.mbps = mbps;
                    status_.width = decW;
                    status_.height = decH;
                    status_.encoderOrDecoderName = decName;
                }
                publishStatus();
                statStartUs = tNow;
                frameCounter = 0;
                byteCounter = 0;
            }
        }

        UsbmuxClient::closeSocket(sock);
        decoder.reset();
    }
}

}  // namespace ipadlink::win
