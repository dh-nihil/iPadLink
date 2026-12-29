#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ipadlink {

inline constexpr uint32_t kProtocolMagic = 0x49504C4Bu;  // "IPLK"
inline constexpr uint16_t kProtocolVersion = 1;
inline constexpr uint16_t kPortWinToIpad = 28490;
inline constexpr uint16_t kPortIpadToWin = 28491;
inline constexpr uint16_t kUsbmuxdPort = 27015;
inline constexpr uint32_t kMaxPayloadSize = 16u * 1024u * 1024u;
inline constexpr size_t kPacketHeaderSize = 16;

enum class PacketType : uint16_t {
    Hello = 0x0001,
    VideoConfig = 0x0002,
    VideoFrame = 0x0003,
    AudioFrame = 0x0004,
    InputPen = 0x0010,
    InputTouch = 0x0011,
    InputPencilAction = 0x0012,
    SettingsSync = 0x0020,
    RequestIdr = 0x0030,
    Ping = 0x0040,
    Pong = 0x0041,
};

enum PacketFlags : uint16_t {
    FlagNone = 0x0000,
    FlagKeyframe = 0x0001,
    FlagConfigIncluded = 0x0002,
    FlagCodecHevc = 0x0004,
    FlagCodecH264 = 0x0008,
    FlagPortrait = 0x0010,
};

enum class EndpointRole : uint8_t {
    Unknown = 0,
    WindowsHost = 1,
    IPadDisplay = 2,
    IPadBroadcast = 3,
};

enum class VideoCodec : uint8_t {
    Hevc = 1,
    H264 = 2,
};

enum class QualityPreset : uint8_t {
    Retina = 0,
    Balanced = 1,
    Fast = 2,
};

enum class InputMode : uint8_t {
    WindowsInk = 0,
    Mouse = 1,
};

enum class SqueezeAction : uint8_t {
    RightClick = 0,
    UndoCtrlZ = 1,
    ToggleEraser = 2,
};

enum class OrientationLock : uint8_t {
    Landscape = 0,
    Auto = 1,
    Portrait = 2,
};

enum class PenPhase : uint8_t {
    Hover = 0,
    Down = 1,
    Move = 2,
    Up = 3,
    Leave = 4,
    Cancel = 5,
};

enum PenFlags : uint8_t {
    PenFlagNone = 0x00,
    PenFlagEraser = 0x01,
    PenFlagBarrelButton = 0x02,
    PenFlagInverted = 0x04,
    PenFlagInRange = 0x08,
};

enum class TouchGesture : uint8_t {
    TapDown = 0,
    TapMove = 1,
    TapUp = 2,
    RightClick = 3,
    Scroll = 4,
    PinchZoom = 5,
};

enum class PencilActionType : uint8_t {
    DoubleTap = 1,
    Squeeze = 2,
};

struct PacketHeader {
    uint32_t magic = kProtocolMagic;
    PacketType type = PacketType::Ping;
    uint16_t flags = FlagNone;
    uint32_t payloadSize = 0;
    uint32_t seq = 0;

    bool operator==(const PacketHeader&) const = default;
};

struct Packet {
    PacketHeader header;
    std::vector<uint8_t> payload;
};

struct HelloPayload {
    static constexpr size_t kSerializedSize = 48;

    uint16_t version = kProtocolVersion;
    EndpointRole role = EndpointRole::Unknown;
    VideoCodec preferredCodec = VideoCodec::Hevc;
    uint32_t nativeWidth = 0;
    uint32_t nativeHeight = 0;
    uint16_t refreshHz = 60;
    uint8_t supportsHevc = 1;
    uint8_t supportsPencilPro = 0;
    std::string deviceName;  // Truncated/padded to 32 UTF-8 bytes

    bool operator==(const HelloPayload&) const = default;
};

struct VideoConfigPayload {
    static constexpr size_t kHeaderSize = 16;

    VideoCodec codec = VideoCodec::Hevc;
    uint8_t reserved0 = 0;
    uint16_t fps = 60;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> extraData;  // Annex-B parameter sets

    bool operator==(const VideoConfigPayload&) const = default;
};

struct VideoFrameHeader {
    static constexpr size_t kSerializedSize = 20;

    uint64_t ptsUs = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    VideoCodec codec = VideoCodec::Hevc;
    uint8_t orientation = 0;  // 0 = Landscape, 1 = Portrait
    uint16_t reserved = 0;

    bool operator==(const VideoFrameHeader&) const = default;
};

struct AudioFrameHeader {
    static constexpr size_t kSerializedSize = 16;

    uint64_t ptsUs = 0;
    uint32_t sampleRate = 48000;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 16;

    bool operator==(const AudioFrameHeader&) const = default;
};

struct InputPenPayload {
    static constexpr size_t kSerializedSize = 20;

    float normX = 0.0f;
    float normY = 0.0f;
    uint16_t pressure = 0;   // 0..1024
    int16_t tiltX = 0;       // -90..90 deg
    int16_t tiltY = 0;       // -90..90 deg
    uint16_t rotation = 0;   // 0..359 deg
    PenPhase phase = PenPhase::Hover;
    uint8_t flags = PenFlagNone;
    uint16_t reserved = 0;

    bool operator==(const InputPenPayload&) const = default;
};

struct InputTouchPayload {
    static constexpr size_t kSerializedSize = 20;

    float normX = 0.0f;
    float normY = 0.0f;
    float deltaX = 0.0f;
    float deltaY = 0.0f;
    TouchGesture gesture = TouchGesture::TapDown;
    uint8_t pointerCount = 1;
    uint16_t reserved = 0;

    bool operator==(const InputTouchPayload&) const = default;
};

struct InputPencilActionPayload {
    static constexpr size_t kSerializedSize = 4;

    PencilActionType action = PencilActionType::DoubleTap;
    uint8_t state = 0;
    uint16_t reserved = 0;

    bool operator==(const InputPencilActionPayload&) const = default;
};

struct SettingsSyncPayload {
    static constexpr size_t kSerializedSize = 12;

    QualityPreset qualityPreset = QualityPreset::Retina;
    VideoCodec codec = VideoCodec::Hevc;
    InputMode inputMode = InputMode::WindowsInk;
    SqueezeAction squeezeAction = SqueezeAction::RightClick;
    OrientationLock orientationLock = OrientationLock::Landscape;
    uint8_t pencilOnlyLock = 0;
    uint8_t showHud = 0;
    uint8_t reserved = 0;
    uint32_t bitrateKbps = 45000;

    bool operator==(const SettingsSyncPayload&) const = default;
};

struct PingPongPayload {
    static constexpr size_t kSerializedSize = 8;

    uint64_t timestampUs = 0;

    bool operator==(const PingPongPayload&) const = default;
};

// Explicit little-endian serialization helpers (safe against unaligned access).
std::vector<uint8_t> serializeHeader(const PacketHeader& header);
bool deserializeHeader(std::span<const uint8_t> data, PacketHeader& out);

std::vector<uint8_t> serializePacket(PacketType type, uint16_t flags, uint32_t seq,
                                     std::span<const uint8_t> payload);

std::vector<uint8_t> serialize(const HelloPayload& p);
bool deserialize(std::span<const uint8_t> data, HelloPayload& out);

std::vector<uint8_t> serialize(const VideoConfigPayload& p);
bool deserialize(std::span<const uint8_t> data, VideoConfigPayload& out);

std::vector<uint8_t> serialize(const VideoFrameHeader& h);
bool deserialize(std::span<const uint8_t> data, VideoFrameHeader& out);

std::vector<uint8_t> serializeVideoFramePacket(uint16_t flags, uint32_t seq,
                                               const VideoFrameHeader& frameHeader,
                                               std::span<const uint8_t> bitstream);

std::vector<uint8_t> serialize(const AudioFrameHeader& h);
bool deserialize(std::span<const uint8_t> data, AudioFrameHeader& out);

std::vector<uint8_t> serializeAudioFramePacket(uint32_t seq,
                                               const AudioFrameHeader& audioHeader,
                                               std::span<const uint8_t> pcmBytes);

std::vector<uint8_t> serialize(const InputPenPayload& p);
bool deserialize(std::span<const uint8_t> data, InputPenPayload& out);

std::vector<uint8_t> serialize(const InputTouchPayload& p);
bool deserialize(std::span<const uint8_t> data, InputTouchPayload& out);

std::vector<uint8_t> serialize(const InputPencilActionPayload& p);
bool deserialize(std::span<const uint8_t> data, InputPencilActionPayload& out);

std::vector<uint8_t> serialize(const SettingsSyncPayload& p);
bool deserialize(std::span<const uint8_t> data, SettingsSyncPayload& out);

std::vector<uint8_t> serialize(const PingPongPayload& p);
bool deserialize(std::span<const uint8_t> data, PingPongPayload& out);

// Incremental TCP byte-stream parser with strict magic and payload size bounds.
class FrameStreamParser {
public:
    enum class Status {
        Ok,
        InvalidMagic,
        PayloadTooLarge,
    };

    explicit FrameStreamParser(uint32_t maxPayloadSize = kMaxPayloadSize);

    Status push(std::span<const uint8_t> bytes, std::vector<Packet>& outPackets);
    void reset();
    [[nodiscard]] size_t bufferedBytes() const noexcept { return buffer_.size(); }

private:
    uint32_t maxPayloadSize_;
    std::vector<uint8_t> buffer_;
    size_t readOffset_ = 0;
};

// Annex-B NALU helpers for HEVC (H.265) and H.264 (AVC).
namespace AnnexB {

struct ParameterSets {
    std::vector<std::vector<uint8_t>> vps;  // HEVC only
    std::vector<std::vector<uint8_t>> sps;
    std::vector<std::vector<uint8_t>> pps;
    [[nodiscard]] bool hasEssential(VideoCodec codec) const noexcept;
    [[nodiscard]] std::vector<uint8_t> toAnnexB(VideoCodec codec) const;
};

std::vector<std::span<const uint8_t>> splitNalus(std::span<const uint8_t> annexB);
uint8_t nalUnitType(VideoCodec codec, std::span<const uint8_t> nal);
ParameterSets extractParameterSets(VideoCodec codec, std::span<const uint8_t> annexB);
bool isKeyframe(VideoCodec codec, std::span<const uint8_t> annexB);
std::vector<uint8_t> annexBToLengthPrefixed(std::span<const uint8_t> annexB);
std::vector<uint8_t> lengthPrefixedToAnnexB(std::span<const uint8_t> lengthPrefixed);

}  // namespace AnnexB

// Apple usbmuxd TCP XML-plist protocol helpers (127.0.0.1:27015).
namespace UsbmuxProtocol {

inline constexpr uint32_t kHeaderSize = 16;
inline constexpr uint32_t kVersionPlist = 1;
inline constexpr uint32_t kMessageTypePlist = 8;

struct UsbmuxHeader {
    uint32_t length = 0;
    uint32_t version = kVersionPlist;
    uint32_t messageType = kMessageTypePlist;
    uint32_t tag = 0;
};

enum class EventKind {
    Unknown,
    Attached,
    Detached,
    Result,
};

struct UsbmuxEvent {
    EventKind kind = EventKind::Unknown;
    uint32_t deviceId = 0;
    std::string serialNumber;
    std::string connectionType;
    int32_t resultNumber = -1;
};

uint16_t byteSwapPort(uint16_t port) noexcept;
std::vector<uint8_t> wrapPlist(std::string_view xml, uint32_t tag);
bool parseHeader(std::span<const uint8_t> data, UsbmuxHeader& out);
std::vector<uint8_t> buildListenPacket(uint32_t tag);
std::vector<uint8_t> buildConnectPacket(uint32_t deviceId, uint16_t port, uint32_t tag);
UsbmuxEvent parseUsbmuxMessage(std::string_view xml);

}  // namespace UsbmuxProtocol

// Coordinate mapping and smart palm rejection math.
namespace InputMath {

struct VirtualScreenPoint {
    int32_t x = 0;
    int32_t y = 0;

    bool operator==(const VirtualScreenPoint&) const = default;
};

VirtualScreenPoint mapNormalizedToVirtualScreen(float normX, float normY,
                                                int32_t monitorLeft, int32_t monitorTop,
                                                int32_t monitorRight, int32_t monitorBottom,
                                                int32_t virtualLeft, int32_t virtualTop);

class PalmRejectionFilter {
public:
    explicit PalmRejectionFilter(uint64_t cooldownMs = 350);

    void setPencilOnlyLock(bool locked) noexcept { pencilOnlyLock_ = locked; }
    [[nodiscard]] bool isPencilOnlyLock() const noexcept { return pencilOnlyLock_; }

    void onPencilEvent(PenPhase phase, uint64_t nowMs) noexcept;
    [[nodiscard]] bool shouldAcceptTouch(uint64_t nowMs) const noexcept;
    void reset() noexcept;

private:
    uint64_t cooldownMs_;
    bool pencilOnlyLock_ = false;
    bool pencilActive_ = false;
    bool hasPencilActivity_ = false;
    uint64_t lastPencilActivityMs_ = 0;
};

}  // namespace InputMath

}  // namespace ipadlink
