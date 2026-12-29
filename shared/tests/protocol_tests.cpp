#include "ipadlink/protocol.hpp"

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace ipadlink;

namespace {

int gFailures = 0;

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        if (!(expr)) {                                                                      \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr "\n";      \
            ++gFailures;                                                                    \
        }                                                                                   \
    } while (0)

bool near(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

void testRoundTrips() {
    HelloPayload hello;
    hello.role = EndpointRole::IPadDisplay;
    hello.preferredCodec = VideoCodec::Hevc;
    hello.nativeWidth = 2360;
    hello.nativeHeight = 1640;
    hello.refreshHz = 60;
    hello.supportsHevc = 1;
    hello.supportsPencilPro = 1;
    hello.deviceName = "iPad Air M3";

    auto helloBytes = serialize(hello);
    CHECK(helloBytes.size() == HelloPayload::kSerializedSize);
    HelloPayload helloOut;
    CHECK(deserialize(helloBytes, helloOut));
    CHECK(helloOut == hello);

    VideoConfigPayload cfg;
    cfg.codec = VideoCodec::Hevc;
    cfg.fps = 60;
    cfg.width = 2360;
    cfg.height = 1640;
    cfg.extraData = {0, 0, 0, 1, 0x40, 0x01, 0x0C, 0x01};
    auto cfgBytes = serialize(cfg);
    VideoConfigPayload cfgOut;
    CHECK(deserialize(cfgBytes, cfgOut));
    CHECK(cfgOut == cfg);

    VideoFrameHeader vfh;
    vfh.ptsUs = 1234567890123ULL;
    vfh.width = 2732;
    vfh.height = 2048;
    vfh.codec = VideoCodec::Hevc;
    vfh.orientation = 1;
    auto vfhBytes = serialize(vfh);
    CHECK(vfhBytes.size() == VideoFrameHeader::kSerializedSize);
    VideoFrameHeader vfhOut;
    CHECK(deserialize(vfhBytes, vfhOut));
    CHECK(vfhOut == vfh);

    AudioFrameHeader afh;
    afh.ptsUs = 987654321ULL;
    afh.sampleRate = 48000;
    afh.channels = 2;
    afh.bitsPerSample = 16;
    auto afhBytes = serialize(afh);
    CHECK(afhBytes.size() == AudioFrameHeader::kSerializedSize);
    AudioFrameHeader afhOut;
    CHECK(deserialize(afhBytes, afhOut));
    CHECK(afhOut == afh);

    InputPenPayload pen;
    pen.normX = 0.25f;
    pen.normY = 0.75f;
    pen.pressure = 768;
    pen.tiltX = -35;
    pen.tiltY = 42;
    pen.rotation = 275;
    pen.phase = PenPhase::Move;
    pen.flags = static_cast<uint8_t>(PenFlagEraser | PenFlagInRange);
    auto penBytes = serialize(pen);
    CHECK(penBytes.size() == InputPenPayload::kSerializedSize);
    InputPenPayload penOut;
    CHECK(deserialize(penBytes, penOut));
    CHECK(near(penOut.normX, pen.normX));
    CHECK(near(penOut.normY, pen.normY));
    CHECK(penOut.pressure == pen.pressure);
    CHECK(penOut.tiltX == pen.tiltX);
    CHECK(penOut.tiltY == pen.tiltY);
    CHECK(penOut.rotation == pen.rotation);
    CHECK(penOut.phase == pen.phase);
    CHECK(penOut.flags == pen.flags);

    InputTouchPayload touch;
    touch.normX = 0.5f;
    touch.normY = 0.4f;
    touch.deltaX = -12.5f;
    touch.deltaY = 24.0f;
    touch.gesture = TouchGesture::Scroll;
    touch.pointerCount = 2;
    auto touchBytes = serialize(touch);
    CHECK(touchBytes.size() == InputTouchPayload::kSerializedSize);
    InputTouchPayload touchOut;
    CHECK(deserialize(touchBytes, touchOut));
    CHECK(near(touchOut.normX, touch.normX));
    CHECK(near(touchOut.deltaX, touch.deltaX));
    CHECK(near(touchOut.deltaY, touch.deltaY));
    CHECK(touchOut.gesture == touch.gesture);
    CHECK(touchOut.pointerCount == 2);

    InputPencilActionPayload action;
    action.action = PencilActionType::Squeeze;
    action.state = 1;
    auto actionBytes = serialize(action);
    CHECK(actionBytes.size() == InputPencilActionPayload::kSerializedSize);
    InputPencilActionPayload actionOut;
    CHECK(deserialize(actionBytes, actionOut));
    CHECK(actionOut == action);

    SettingsSyncPayload settings;
    settings.qualityPreset = QualityPreset::Balanced;
    settings.codec = VideoCodec::H264;
    settings.inputMode = InputMode::Mouse;
    settings.squeezeAction = SqueezeAction::UndoCtrlZ;
    settings.orientationLock = OrientationLock::Auto;
    settings.pencilOnlyLock = 1;
    settings.showHud = 1;
    settings.bitrateKbps = 35000;
    auto settingsBytes = serialize(settings);
    CHECK(settingsBytes.size() == SettingsSyncPayload::kSerializedSize);
    SettingsSyncPayload settingsOut;
    CHECK(deserialize(settingsBytes, settingsOut));
    CHECK(settingsOut == settings);

    PingPongPayload ping{0x0102030405060708ULL};
    auto pingBytes = serialize(ping);
    CHECK(pingBytes.size() == PingPongPayload::kSerializedSize);
    PingPongPayload pingOut;
    CHECK(deserialize(pingBytes, pingOut));
    CHECK(pingOut == ping);

    // Truncated input rejected.
    CHECK(!deserialize(std::span<const uint8_t>(helloBytes.data(), 10), helloOut));
    CHECK(!deserialize(std::span<const uint8_t>(cfgBytes.data(), cfgBytes.size() - 1), cfgOut));
}

void testStreamParser() {
    std::vector<uint8_t> stream;
    const auto p1 = serializePacket(PacketType::Ping, FlagNone, 1, serialize(PingPongPayload{100}));
    const std::vector<uint8_t> bitstream = {0, 0, 0, 1, 0x26, 0x01, 0xAA, 0xBB};
    const auto p2 = serializeVideoFramePacket(FlagKeyframe | FlagCodecHevc, 2,
                                              VideoFrameHeader{555, 2360, 1640, VideoCodec::Hevc, 0, 0},
                                              bitstream);
    stream.insert(stream.end(), p1.begin(), p1.end());
    stream.insert(stream.end(), p2.begin(), p2.end());

    // Push 1 byte at a time to exercise full fragmentation.
    FrameStreamParser parser;
    std::vector<Packet> out;
    for (uint8_t b : stream) {
        std::span<const uint8_t> one(&b, 1);
        CHECK(parser.push(one, out) == FrameStreamParser::Status::Ok);
    }
    CHECK(out.size() == 2);
    CHECK(parser.bufferedBytes() == 0);
    CHECK(out[0].header.type == PacketType::Ping);
    CHECK(out[0].header.seq == 1);
    CHECK(out[1].header.type == PacketType::VideoFrame);
    CHECK((out[1].header.flags & FlagKeyframe) != 0);
    CHECK((out[1].header.flags & FlagCodecHevc) != 0);
    CHECK(out[1].payload.size() == VideoFrameHeader::kSerializedSize + bitstream.size());

    // Corrupt magic rejected.
    const std::vector<uint8_t> badMagic = {0xDE, 0xAD, 0xBE, 0xEF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    out.clear();
    CHECK(parser.push(badMagic, out) == FrameStreamParser::Status::InvalidMagic);

    // Oversized payload rejected.
    PacketHeader tooBig{kProtocolMagic, PacketType::VideoFrame, FlagNone, kMaxPayloadSize + 1, 9};
    auto bigHdr = serializeHeader(tooBig);
    CHECK(parser.push(bigHdr, out) == FrameStreamParser::Status::PayloadTooLarge);
}

void testAnnexB() {
    // HEVC: VPS (32 -> 0x40), SPS (33 -> 0x42), PPS (34 -> 0x44), IDR_W_RADL (19 -> 0x26)
    const std::vector<uint8_t> hevcStream = {
        0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C,
        0x00, 0x00, 0x01,       0x42, 0x01, 0x01, 0x02,
        0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC0,
        0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xDE, 0xAD,
    };

    const auto hevcNalus = AnnexB::splitNalus(hevcStream);
    CHECK(hevcNalus.size() == 4);
    CHECK(AnnexB::nalUnitType(VideoCodec::Hevc, hevcNalus[0]) == 32);
    CHECK(AnnexB::nalUnitType(VideoCodec::Hevc, hevcNalus[1]) == 33);
    CHECK(AnnexB::nalUnitType(VideoCodec::Hevc, hevcNalus[2]) == 34);
    CHECK(AnnexB::nalUnitType(VideoCodec::Hevc, hevcNalus[3]) == 19);
    CHECK(AnnexB::isKeyframe(VideoCodec::Hevc, hevcStream));

    const auto hevcParams = AnnexB::extractParameterSets(VideoCodec::Hevc, hevcStream);
    CHECK(hevcParams.hasEssential(VideoCodec::Hevc));
    CHECK(hevcParams.vps.size() == 1);
    CHECK(hevcParams.sps.size() == 1);
    CHECK(hevcParams.pps.size() == 1);

    const auto hevcRebuilt = hevcParams.toAnnexB(VideoCodec::Hevc);
    CHECK(AnnexB::splitNalus(hevcRebuilt).size() == 3);

    // Non-keyframe HEVC (TRAIL_R = 1 -> 0x02)
    const std::vector<uint8_t> hevcP = {0, 0, 0, 1, 0x02, 0x01, 0xFF};
    CHECK(!AnnexB::isKeyframe(VideoCodec::Hevc, hevcP));

    // Length-prefixed round-trip.
    const auto hvcc = AnnexB::annexBToLengthPrefixed(hevcStream);
    const auto backToAnnexB = AnnexB::lengthPrefixedToAnnexB(hvcc);
    const auto backNalus = AnnexB::splitNalus(backToAnnexB);
    CHECK(backNalus.size() == 4);
    CHECK(backNalus[3].size() == 4);
    CHECK(backNalus[3][2] == 0xDE && backNalus[3][3] == 0xAD);

    // H.264: SPS (7 -> 0x67), PPS (8 -> 0x68), IDR (5 -> 0x65)
    const std::vector<uint8_t> h264Stream = {
        0, 0, 0, 1, 0x67, 0x64, 0x00, 0x2A,
        0, 0, 0, 1, 0x68, 0xEE, 0x3C,
        0, 0, 0, 1, 0x65, 0x88, 0x84,
    };
    const auto h264Params = AnnexB::extractParameterSets(VideoCodec::H264, h264Stream);
    CHECK(h264Params.hasEssential(VideoCodec::H264));
    CHECK(AnnexB::isKeyframe(VideoCodec::H264, h264Stream));

    const std::vector<uint8_t> h264P = {0, 0, 0, 1, 0x41, 0x9A, 0x01};
    CHECK(!AnnexB::isKeyframe(VideoCodec::H264, h264P));
}

void testUsbmux() {
    CHECK(UsbmuxProtocol::byteSwapPort(kPortWinToIpad) == 19055);
    CHECK(UsbmuxProtocol::byteSwapPort(kPortIpadToWin) == 19311);

    const auto listenPkt = UsbmuxProtocol::buildListenPacket(7);
    UsbmuxProtocol::UsbmuxHeader lh;
    CHECK(UsbmuxProtocol::parseHeader(listenPkt, lh));
    CHECK(lh.length == listenPkt.size());
    CHECK(lh.version == 1);
    CHECK(lh.messageType == 8);
    CHECK(lh.tag == 7);
    const std::string listenXml(listenPkt.begin() + 16, listenPkt.end());
    CHECK(listenXml.find("<string>Listen</string>") != std::string::npos);

    const auto connPkt = UsbmuxProtocol::buildConnectPacket(42, kPortWinToIpad, 8);
    const std::string connXml(connPkt.begin() + 16, connPkt.end());
    CHECK(connXml.find("<integer>42</integer>") != std::string::npos);
    CHECK(connXml.find("<integer>19055</integer>") != std::string::npos);

    const std::string attachedXml =
        "<plist><dict>"
        "<key>DeviceID</key><integer>15</integer>"
        "<key>MessageType</key><string>Attached</string>"
        "<key>Properties</key><dict>"
        "<key>ConnectionType</key><string>USB</string>"
        "<key>DeviceID</key><integer>15</integer>"
        "<key>SerialNumber</key><string>00008132-001234567890001E</string>"
        "</dict></dict></plist>";
    const auto evA = UsbmuxProtocol::parseUsbmuxMessage(attachedXml);
    CHECK(evA.kind == UsbmuxProtocol::EventKind::Attached);
    CHECK(evA.deviceId == 15);
    CHECK(evA.connectionType == "USB");
    CHECK(evA.serialNumber == "00008132-001234567890001E");

    const std::string detachedXml =
        "<plist><dict><key>DeviceID</key><integer>15</integer>"
        "<key>MessageType</key><string>Detached</string></dict></plist>";
    const auto evD = UsbmuxProtocol::parseUsbmuxMessage(detachedXml);
    CHECK(evD.kind == UsbmuxProtocol::EventKind::Detached);
    CHECK(evD.deviceId == 15);

    const std::string resultXml =
        "<plist><dict><key>MessageType</key><string>Result</string>"
        "<key>Number</key><integer>0</integer></dict></plist>";
    const auto evR = UsbmuxProtocol::parseUsbmuxMessage(resultXml);
    CHECK(evR.kind == UsbmuxProtocol::EventKind::Result);
    CHECK(evR.resultNumber == 0);
}

void testInputMath() {
    // Monitor sits ABOVE and LEFT of primary: virtual origin is (-2360, -314).
    const auto topLeft = InputMath::mapNormalizedToVirtualScreen(
        0.0f, 0.0f, -2360, -314, 0, 1326, -2360, -314);
    CHECK((topLeft == InputMath::VirtualScreenPoint{0, 0}));

    // Bottom-right corner clamps cleanly.
    const auto bottomRight = InputMath::mapNormalizedToVirtualScreen(
        1.5f, 1.2f, -2360, -314, 0, 1326, -2360, -314);
    CHECK((bottomRight == InputMath::VirtualScreenPoint{2359, 1639}));

    // Monitor to the right of primary 1920x1080, virtual origin (0, 0).
    const auto mid = InputMath::mapNormalizedToVirtualScreen(
        0.5f, 0.5f, 1920, 0, 1920 + 2360, 1640, 0, 0);
    CHECK((mid == InputMath::VirtualScreenPoint{1920 + 1180, 820}));

    // Palm rejection filter.
    InputMath::PalmRejectionFilter palm(350);
    CHECK(palm.shouldAcceptTouch(100));
    palm.onPencilEvent(PenPhase::Hover, 1000);
    CHECK(!palm.shouldAcceptTouch(1010));
    palm.onPencilEvent(PenPhase::Down, 1050);
    CHECK(!palm.shouldAcceptTouch(1100));
    palm.onPencilEvent(PenPhase::Up, 1200);
    CHECK(!palm.shouldAcceptTouch(1300));
    palm.onPencilEvent(PenPhase::Leave, 1500);
    CHECK(!palm.shouldAcceptTouch(1700));  // Within 350ms cooldown
    CHECK(!palm.shouldAcceptTouch(1849));
    CHECK(palm.shouldAcceptTouch(1850));   // Cooldown expired

    palm.setPencilOnlyLock(true);
    CHECK(!palm.shouldAcceptTouch(5000));
    palm.setPencilOnlyLock(false);
    CHECK(palm.shouldAcceptTouch(5000));
}

}  // namespace

int main() {
    testRoundTrips();
    testStreamParser();
    testAnnexB();
    testUsbmux();
    testInputMath();

    if (gFailures == 0) {
        std::cout << "ALL PROTOCOL TESTS PASSED\n";
        return EXIT_SUCCESS;
    }
    std::cerr << gFailures << " test assertion(s) failed.\n";
    return EXIT_FAILURE;
}
