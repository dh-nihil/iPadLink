#include "ipadlink/protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

namespace ipadlink {

namespace {

inline void writeU8(std::vector<uint8_t>& buf, uint8_t v) {
    buf.push_back(v);
}

inline void writeU16LE(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void writeI16LE(std::vector<uint8_t>& buf, int16_t v) {
    writeU16LE(buf, static_cast<uint16_t>(v));
}

inline void writeU32LE(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void writeU64LE(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

inline void writeF32LE(std::vector<uint8_t>& buf, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    writeU32LE(buf, bits);
}

inline uint8_t readU8(std::span<const uint8_t> d, size_t off) {
    return d[off];
}

inline uint16_t readU16LE(std::span<const uint8_t> d, size_t off) {
    return static_cast<uint16_t>(d[off]) |
           (static_cast<uint16_t>(d[off + 1]) << 8);
}

inline int16_t readI16LE(std::span<const uint8_t> d, size_t off) {
    return static_cast<int16_t>(readU16LE(d, off));
}

inline uint32_t readU32LE(std::span<const uint8_t> d, size_t off) {
    return static_cast<uint32_t>(d[off]) |
           (static_cast<uint32_t>(d[off + 1]) << 8) |
           (static_cast<uint32_t>(d[off + 2]) << 16) |
           (static_cast<uint32_t>(d[off + 3]) << 24);
}

inline uint64_t readU64LE(std::span<const uint8_t> d, size_t off) {
    uint64_t out = 0;
    for (int i = 0; i < 8; ++i) {
        out |= static_cast<uint64_t>(d[off + i]) << (i * 8);
    }
    return out;
}

inline float readF32LE(std::span<const uint8_t> d, size_t off) {
    const uint32_t bits = readU32LE(d, off);
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

inline void appendStartCode4(std::vector<uint8_t>& out) {
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
}

std::optional<std::string> extractPlistValueAfterKey(std::string_view xml,
                                                     std::string_view key,
                                                     std::string_view valueTag) {
    const std::string keyPattern = "<key>" + std::string(key) + "</key>";
    const size_t keyPos = xml.find(keyPattern);
    if (keyPos == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string openTag = "<" + std::string(valueTag) + ">";
    const std::string closeTag = "</" + std::string(valueTag) + ">";
    const size_t searchStart = keyPos + keyPattern.size();
    const size_t valStart = xml.find(openTag, searchStart);
    if (valStart == std::string_view::npos) {
        return std::nullopt;
    }
    // Ensure we didn't jump past a sibling <key> tag.
    const size_t nextKey = xml.find("<key>", searchStart);
    if (nextKey != std::string_view::npos && nextKey < valStart) {
        return std::nullopt;
    }
    const size_t contentStart = valStart + openTag.size();
    const size_t valEnd = xml.find(closeTag, contentStart);
    if (valEnd == std::string_view::npos) {
        return std::nullopt;
    }
    return std::string(xml.substr(contentStart, valEnd - contentStart));
}

}  // namespace

std::vector<uint8_t> serializeHeader(const PacketHeader& header) {
    std::vector<uint8_t> out;
    out.reserve(kPacketHeaderSize);
    writeU32LE(out, header.magic);
    writeU16LE(out, static_cast<uint16_t>(header.type));
    writeU16LE(out, header.flags);
    writeU32LE(out, header.payloadSize);
    writeU32LE(out, header.seq);
    return out;
}

bool deserializeHeader(std::span<const uint8_t> data, PacketHeader& out) {
    if (data.size() < kPacketHeaderSize) {
        return false;
    }
    out.magic = readU32LE(data, 0);
    out.type = static_cast<PacketType>(readU16LE(data, 4));
    out.flags = readU16LE(data, 6);
    out.payloadSize = readU32LE(data, 8);
    out.seq = readU32LE(data, 12);
    return true;
}

std::vector<uint8_t> serializePacket(PacketType type, uint16_t flags, uint32_t seq,
                                     std::span<const uint8_t> payload) {
    PacketHeader header;
    header.magic = kProtocolMagic;
    header.type = type;
    header.flags = flags;
    header.payloadSize = static_cast<uint32_t>(payload.size());
    header.seq = seq;

    std::vector<uint8_t> out;
    out.reserve(kPacketHeaderSize + payload.size());
    auto h = serializeHeader(header);
    out.insert(out.end(), h.begin(), h.end());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<uint8_t> serialize(const HelloPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(HelloPayload::kSerializedSize);
    writeU16LE(out, p.version);
    writeU8(out, static_cast<uint8_t>(p.role));
    writeU8(out, static_cast<uint8_t>(p.preferredCodec));
    writeU32LE(out, p.nativeWidth);
    writeU32LE(out, p.nativeHeight);
    writeU16LE(out, p.refreshHz);
    writeU8(out, p.supportsHevc);
    writeU8(out, p.supportsPencilPro);

    const size_t copyLen = std::min<size_t>(p.deviceName.size(), 31);
    for (size_t i = 0; i < 32; ++i) {
        out.push_back(i < copyLen ? static_cast<uint8_t>(p.deviceName[i]) : 0);
    }
    return out;
}

bool deserialize(std::span<const uint8_t> data, HelloPayload& out) {
    if (data.size() < HelloPayload::kSerializedSize) {
        return false;
    }
    out.version = readU16LE(data, 0);
    out.role = static_cast<EndpointRole>(readU8(data, 2));
    out.preferredCodec = static_cast<VideoCodec>(readU8(data, 3));
    out.nativeWidth = readU32LE(data, 4);
    out.nativeHeight = readU32LE(data, 8);
    out.refreshHz = readU16LE(data, 12);
    out.supportsHevc = readU8(data, 14);
    out.supportsPencilPro = readU8(data, 15);

    const char* namePtr = reinterpret_cast<const char*>(data.data() + 16);
    size_t len = 0;
    while (len < 32 && namePtr[len] != '\0') {
        ++len;
    }
    out.deviceName.assign(namePtr, len);
    return true;
}

std::vector<uint8_t> serialize(const VideoConfigPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(VideoConfigPayload::kHeaderSize + p.extraData.size());
    writeU8(out, static_cast<uint8_t>(p.codec));
    writeU8(out, p.reserved0);
    writeU16LE(out, p.fps);
    writeU32LE(out, p.width);
    writeU32LE(out, p.height);
    writeU32LE(out, static_cast<uint32_t>(p.extraData.size()));
    out.insert(out.end(), p.extraData.begin(), p.extraData.end());
    return out;
}

bool deserialize(std::span<const uint8_t> data, VideoConfigPayload& out) {
    if (data.size() < VideoConfigPayload::kHeaderSize) {
        return false;
    }
    const uint32_t extraSize = readU32LE(data, 12);
    if (extraSize > data.size() - VideoConfigPayload::kHeaderSize) {
        return false;
    }
    out.codec = static_cast<VideoCodec>(readU8(data, 0));
    out.reserved0 = readU8(data, 1);
    out.fps = readU16LE(data, 2);
    out.width = readU32LE(data, 4);
    out.height = readU32LE(data, 8);
    out.extraData.assign(data.begin() + VideoConfigPayload::kHeaderSize,
                         data.begin() + VideoConfigPayload::kHeaderSize + extraSize);
    return true;
}

std::vector<uint8_t> serialize(const VideoFrameHeader& h) {
    std::vector<uint8_t> out;
    out.reserve(VideoFrameHeader::kSerializedSize);
    writeU64LE(out, h.ptsUs);
    writeU32LE(out, h.width);
    writeU32LE(out, h.height);
    writeU8(out, static_cast<uint8_t>(h.codec));
    writeU8(out, h.orientation);
    writeU16LE(out, h.reserved);
    return out;
}

bool deserialize(std::span<const uint8_t> data, VideoFrameHeader& out) {
    if (data.size() < VideoFrameHeader::kSerializedSize) {
        return false;
    }
    out.ptsUs = readU64LE(data, 0);
    out.width = readU32LE(data, 8);
    out.height = readU32LE(data, 12);
    out.codec = static_cast<VideoCodec>(readU8(data, 16));
    out.orientation = readU8(data, 17);
    out.reserved = readU16LE(data, 18);
    return true;
}

std::vector<uint8_t> serializeVideoFramePacket(uint16_t flags, uint32_t seq,
                                               const VideoFrameHeader& frameHeader,
                                               std::span<const uint8_t> bitstream) {
    const size_t payloadSize = VideoFrameHeader::kSerializedSize + bitstream.size();
    PacketHeader header{
        kProtocolMagic,
        PacketType::VideoFrame,
        flags,
        static_cast<uint32_t>(payloadSize),
        seq,
    };
    std::vector<uint8_t> out;
    out.reserve(kPacketHeaderSize + payloadSize);
    auto h = serializeHeader(header);
    auto fh = serialize(frameHeader);
    out.insert(out.end(), h.begin(), h.end());
    out.insert(out.end(), fh.begin(), fh.end());
    out.insert(out.end(), bitstream.begin(), bitstream.end());
    return out;
}

std::vector<uint8_t> serialize(const AudioFrameHeader& h) {
    std::vector<uint8_t> out;
    out.reserve(AudioFrameHeader::kSerializedSize);
    writeU64LE(out, h.ptsUs);
    writeU32LE(out, h.sampleRate);
    writeU16LE(out, h.channels);
    writeU16LE(out, h.bitsPerSample);
    return out;
}

bool deserialize(std::span<const uint8_t> data, AudioFrameHeader& out) {
    if (data.size() < AudioFrameHeader::kSerializedSize) {
        return false;
    }
    out.ptsUs = readU64LE(data, 0);
    out.sampleRate = readU32LE(data, 8);
    out.channels = readU16LE(data, 12);
    out.bitsPerSample = readU16LE(data, 14);
    return true;
}

std::vector<uint8_t> serializeAudioFramePacket(uint32_t seq,
                                               const AudioFrameHeader& audioHeader,
                                               std::span<const uint8_t> pcmBytes) {
    const size_t payloadSize = AudioFrameHeader::kSerializedSize + pcmBytes.size();
    PacketHeader header{
        kProtocolMagic,
        PacketType::AudioFrame,
        FlagNone,
        static_cast<uint32_t>(payloadSize),
        seq,
    };
    std::vector<uint8_t> out;
    out.reserve(kPacketHeaderSize + payloadSize);
    auto h = serializeHeader(header);
    auto ah = serialize(audioHeader);
    out.insert(out.end(), h.begin(), h.end());
    out.insert(out.end(), ah.begin(), ah.end());
    out.insert(out.end(), pcmBytes.begin(), pcmBytes.end());
    return out;
}

std::vector<uint8_t> serialize(const InputPenPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(InputPenPayload::kSerializedSize);
    writeF32LE(out, p.normX);
    writeF32LE(out, p.normY);
    writeU16LE(out, p.pressure);
    writeI16LE(out, p.tiltX);
    writeI16LE(out, p.tiltY);
    writeU16LE(out, p.rotation);
    writeU8(out, static_cast<uint8_t>(p.phase));
    writeU8(out, p.flags);
    writeU16LE(out, p.reserved);
    return out;
}

bool deserialize(std::span<const uint8_t> data, InputPenPayload& out) {
    if (data.size() < InputPenPayload::kSerializedSize) {
        return false;
    }
    out.normX = readF32LE(data, 0);
    out.normY = readF32LE(data, 4);
    out.pressure = readU16LE(data, 8);
    out.tiltX = readI16LE(data, 10);
    out.tiltY = readI16LE(data, 12);
    out.rotation = readU16LE(data, 14);
    out.phase = static_cast<PenPhase>(readU8(data, 16));
    out.flags = readU8(data, 17);
    out.reserved = readU16LE(data, 18);
    return true;
}

std::vector<uint8_t> serialize(const InputTouchPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(InputTouchPayload::kSerializedSize);
    writeF32LE(out, p.normX);
    writeF32LE(out, p.normY);
    writeF32LE(out, p.deltaX);
    writeF32LE(out, p.deltaY);
    writeU8(out, static_cast<uint8_t>(p.gesture));
    writeU8(out, p.pointerCount);
    writeU16LE(out, p.reserved);
    return out;
}

bool deserialize(std::span<const uint8_t> data, InputTouchPayload& out) {
    if (data.size() < InputTouchPayload::kSerializedSize) {
        return false;
    }
    out.normX = readF32LE(data, 0);
    out.normY = readF32LE(data, 4);
    out.deltaX = readF32LE(data, 8);
    out.deltaY = readF32LE(data, 12);
    out.gesture = static_cast<TouchGesture>(readU8(data, 16));
    out.pointerCount = readU8(data, 17);
    out.reserved = readU16LE(data, 18);
    return true;
}

std::vector<uint8_t> serialize(const InputPencilActionPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(InputPencilActionPayload::kSerializedSize);
    writeU8(out, static_cast<uint8_t>(p.action));
    writeU8(out, p.state);
    writeU16LE(out, p.reserved);
    return out;
}

bool deserialize(std::span<const uint8_t> data, InputPencilActionPayload& out) {
    if (data.size() < InputPencilActionPayload::kSerializedSize) {
        return false;
    }
    out.action = static_cast<PencilActionType>(readU8(data, 0));
    out.state = readU8(data, 1);
    out.reserved = readU16LE(data, 2);
    return true;
}

std::vector<uint8_t> serialize(const SettingsSyncPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(SettingsSyncPayload::kSerializedSize);
    writeU8(out, static_cast<uint8_t>(p.qualityPreset));
    writeU8(out, static_cast<uint8_t>(p.codec));
    writeU8(out, static_cast<uint8_t>(p.inputMode));
    writeU8(out, static_cast<uint8_t>(p.squeezeAction));
    writeU8(out, static_cast<uint8_t>(p.orientationLock));
    writeU8(out, p.pencilOnlyLock);
    writeU8(out, p.showHud);
    writeU8(out, p.reserved);
    writeU32LE(out, p.bitrateKbps);
    return out;
}

bool deserialize(std::span<const uint8_t> data, SettingsSyncPayload& out) {
    if (data.size() < SettingsSyncPayload::kSerializedSize) {
        return false;
    }
    out.qualityPreset = static_cast<QualityPreset>(readU8(data, 0));
    out.codec = static_cast<VideoCodec>(readU8(data, 1));
    out.inputMode = static_cast<InputMode>(readU8(data, 2));
    out.squeezeAction = static_cast<SqueezeAction>(readU8(data, 3));
    out.orientationLock = static_cast<OrientationLock>(readU8(data, 4));
    out.pencilOnlyLock = readU8(data, 5);
    out.showHud = readU8(data, 6);
    out.reserved = readU8(data, 7);
    out.bitrateKbps = readU32LE(data, 8);
    return true;
}

std::vector<uint8_t> serialize(const PingPongPayload& p) {
    std::vector<uint8_t> out;
    out.reserve(PingPongPayload::kSerializedSize);
    writeU64LE(out, p.timestampUs);
    return out;
}

bool deserialize(std::span<const uint8_t> data, PingPongPayload& out) {
    if (data.size() < PingPongPayload::kSerializedSize) {
        return false;
    }
    out.timestampUs = readU64LE(data, 0);
    return true;
}

// FrameStreamParser

FrameStreamParser::FrameStreamParser(uint32_t maxPayloadSize)
    : maxPayloadSize_(maxPayloadSize) {}

FrameStreamParser::Status FrameStreamParser::push(std::span<const uint8_t> bytes,
                                                  std::vector<Packet>& outPackets) {
    if (!bytes.empty()) {
        if (readOffset_ > 0 && readOffset_ == buffer_.size()) {
            buffer_.clear();
            readOffset_ = 0;
        }
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    }

    while (buffer_.size() - readOffset_ >= kPacketHeaderSize) {
        PacketHeader header;
        std::span<const uint8_t> headerSpan(buffer_.data() + readOffset_, kPacketHeaderSize);
        if (!deserializeHeader(headerSpan, header)) {
            break;
        }
        if (header.magic != kProtocolMagic) {
            reset();
            return Status::InvalidMagic;
        }
        if (header.payloadSize > maxPayloadSize_) {
            reset();
            return Status::PayloadTooLarge;
        }

        const size_t totalSize = kPacketHeaderSize + static_cast<size_t>(header.payloadSize);
        if (buffer_.size() - readOffset_ < totalSize) {
            break;
        }

        Packet pkt;
        pkt.header = header;
        pkt.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(readOffset_ + kPacketHeaderSize),
                           buffer_.begin() + static_cast<std::ptrdiff_t>(readOffset_ + totalSize));
        outPackets.push_back(std::move(pkt));
        readOffset_ += totalSize;
    }

    if (readOffset_ == buffer_.size()) {
        buffer_.clear();
        readOffset_ = 0;
    } else if (readOffset_ > 65536 || readOffset_ > buffer_.size() / 2) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(readOffset_));
        readOffset_ = 0;
    }

    return Status::Ok;
}

void FrameStreamParser::reset() {
    buffer_.clear();
    readOffset_ = 0;
}

// AnnexB

namespace AnnexB {

bool ParameterSets::hasEssential(VideoCodec codec) const noexcept {
    if (codec == VideoCodec::Hevc) {
        return !vps.empty() && !sps.empty() && !pps.empty();
    }
    return !sps.empty() && !pps.empty();
}

std::vector<uint8_t> ParameterSets::toAnnexB(VideoCodec codec) const {
    std::vector<uint8_t> out;
    if (codec == VideoCodec::Hevc) {
        for (const auto& n : vps) {
            appendStartCode4(out);
            out.insert(out.end(), n.begin(), n.end());
        }
    }
    for (const auto& n : sps) {
        appendStartCode4(out);
        out.insert(out.end(), n.begin(), n.end());
    }
    for (const auto& n : pps) {
        appendStartCode4(out);
        out.insert(out.end(), n.begin(), n.end());
    }
    return out;
}

static size_t findStartCode(std::span<const uint8_t> data, size_t start, size_t& scLen) {
    for (size_t i = start; i + 3 <= data.size(); ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            if (data[i + 2] == 0x01) {
                scLen = 3;
                return i;
            }
            if (i + 4 <= data.size() && data[i + 2] == 0x00 && data[i + 3] == 0x01) {
                scLen = 4;
                return i;
            }
        }
    }
    scLen = 0;
    return data.size();
}

std::vector<std::span<const uint8_t>> splitNalus(std::span<const uint8_t> annexB) {
    std::vector<std::span<const uint8_t>> nalus;
    size_t scLen = 0;
    size_t pos = findStartCode(annexB, 0, scLen);
    while (pos < annexB.size()) {
        const size_t nalStart = pos + scLen;
        size_t nextScLen = 0;
        const size_t nextPos = findStartCode(annexB, nalStart, nextScLen);
        if (nextPos > nalStart) {
            nalus.push_back(annexB.subspan(nalStart, nextPos - nalStart));
        }
        pos = nextPos;
        scLen = nextScLen;
    }
    return nalus;
}

uint8_t nalUnitType(VideoCodec codec, std::span<const uint8_t> nal) {
    if (nal.empty()) {
        return 0xFF;
    }
    if (codec == VideoCodec::Hevc) {
        return static_cast<uint8_t>((nal[0] >> 1) & 0x3Fu);
    }
    return static_cast<uint8_t>(nal[0] & 0x1Fu);
}

ParameterSets extractParameterSets(VideoCodec codec, std::span<const uint8_t> annexB) {
    ParameterSets sets;
    for (const auto nal : splitNalus(annexB)) {
        const uint8_t type = nalUnitType(codec, nal);
        if (codec == VideoCodec::Hevc) {
            if (type == 32) {
                sets.vps.emplace_back(nal.begin(), nal.end());
            } else if (type == 33) {
                sets.sps.emplace_back(nal.begin(), nal.end());
            } else if (type == 34) {
                sets.pps.emplace_back(nal.begin(), nal.end());
            }
        } else {
            if (type == 7) {
                sets.sps.emplace_back(nal.begin(), nal.end());
            } else if (type == 8) {
                sets.pps.emplace_back(nal.begin(), nal.end());
            }
        }
    }
    return sets;
}

bool isKeyframe(VideoCodec codec, std::span<const uint8_t> annexB) {
    for (const auto nal : splitNalus(annexB)) {
        const uint8_t type = nalUnitType(codec, nal);
        if (codec == VideoCodec::Hevc) {
            // HEVC IRAP: BLA (16..18), IDR (19..20), CRA (21)
            if (type >= 16 && type <= 21) {
                return true;
            }
        } else {
            // H.264 IDR slice = 5
            if (type == 5) {
                return true;
            }
        }
    }
    return false;
}

std::vector<uint8_t> annexBToLengthPrefixed(std::span<const uint8_t> annexB) {
    std::vector<uint8_t> out;
    const auto nalus = splitNalus(annexB);
    out.reserve(annexB.size() + nalus.size() * 4);
    for (const auto nal : nalus) {
        const uint32_t len = static_cast<uint32_t>(nal.size());
        out.push_back(static_cast<uint8_t>((len >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((len >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(len & 0xFFu));
        out.insert(out.end(), nal.begin(), nal.end());
    }
    return out;
}

std::vector<uint8_t> lengthPrefixedToAnnexB(std::span<const uint8_t> lengthPrefixed) {
    std::vector<uint8_t> out;
    size_t off = 0;
    while (off + 4 <= lengthPrefixed.size()) {
        const uint32_t len = (static_cast<uint32_t>(lengthPrefixed[off]) << 24) |
                             (static_cast<uint32_t>(lengthPrefixed[off + 1]) << 16) |
                             (static_cast<uint32_t>(lengthPrefixed[off + 2]) << 8) |
                             static_cast<uint32_t>(lengthPrefixed[off + 3]);
        off += 4;
        if (len == 0 || len > lengthPrefixed.size() - off) {
            break;
        }
        appendStartCode4(out);
        out.insert(out.end(), lengthPrefixed.begin() + static_cast<std::ptrdiff_t>(off),
                   lengthPrefixed.begin() + static_cast<std::ptrdiff_t>(off + len));
        off += len;
    }
    return out;
}

}  // namespace AnnexB

// UsbmuxProtocol

namespace UsbmuxProtocol {

uint16_t byteSwapPort(uint16_t port) noexcept {
    return static_cast<uint16_t>((port >> 8) | ((port & 0xFFu) << 8));
}

std::vector<uint8_t> wrapPlist(std::string_view xml, uint32_t tag) {
    const uint32_t totalLen = static_cast<uint32_t>(kHeaderSize + xml.size());
    std::vector<uint8_t> out;
    out.reserve(totalLen);
    writeU32LE(out, totalLen);
    writeU32LE(out, kVersionPlist);
    writeU32LE(out, kMessageTypePlist);
    writeU32LE(out, tag);
    out.insert(out.end(), xml.begin(), xml.end());
    return out;
}

bool parseHeader(std::span<const uint8_t> data, UsbmuxHeader& out) {
    if (data.size() < kHeaderSize) {
        return false;
    }
    out.length = readU32LE(data, 0);
    out.version = readU32LE(data, 4);
    out.messageType = readU32LE(data, 8);
    out.tag = readU32LE(data, 12);
    return true;
}

std::vector<uint8_t> buildListenPacket(uint32_t tag) {
    static constexpr std::string_view kListenXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n"
        "<dict>\n"
        "  <key>ClientVersionString</key><string>iPadLink-1.0</string>\n"
        "  <key>MessageType</key><string>Listen</string>\n"
        "  <key>ProgName</key><string>iPadLink</string>\n"
        "</dict>\n"
        "</plist>\n";
    return wrapPlist(kListenXml, tag);
}

std::vector<uint8_t> buildConnectPacket(uint32_t deviceId, uint16_t port, uint32_t tag) {
    const uint16_t swapped = byteSwapPort(port);
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        << "<plist version=\"1.0\">\n"
        << "<dict>\n"
        << "  <key>ClientVersionString</key><string>iPadLink-1.0</string>\n"
        << "  <key>DeviceID</key><integer>" << deviceId << "</integer>\n"
        << "  <key>MessageType</key><string>Connect</string>\n"
        << "  <key>PortNumber</key><integer>" << swapped << "</integer>\n"
        << "  <key>ProgName</key><string>iPadLink</string>\n"
        << "</dict>\n"
        << "</plist>\n";
    return wrapPlist(oss.str(), tag);
}

UsbmuxEvent parseUsbmuxMessage(std::string_view xml) {
    UsbmuxEvent ev;
    const auto msgType = extractPlistValueAfterKey(xml, "MessageType", "string");
    if (!msgType) {
        return ev;
    }

    if (*msgType == "Attached") {
        ev.kind = EventKind::Attached;
        if (auto devId = extractPlistValueAfterKey(xml, "DeviceID", "integer")) {
            try {
                ev.deviceId = static_cast<uint32_t>(std::stoul(*devId));
            } catch (...) {
                ev.deviceId = 0;
            }
        }
        if (auto serial = extractPlistValueAfterKey(xml, "SerialNumber", "string")) {
            ev.serialNumber = *serial;
        }
        if (auto conn = extractPlistValueAfterKey(xml, "ConnectionType", "string")) {
            ev.connectionType = *conn;
        }
    } else if (*msgType == "Detached") {
        ev.kind = EventKind::Detached;
        if (auto devId = extractPlistValueAfterKey(xml, "DeviceID", "integer")) {
            try {
                ev.deviceId = static_cast<uint32_t>(std::stoul(*devId));
            } catch (...) {
                ev.deviceId = 0;
            }
        }
    } else if (*msgType == "Result") {
        ev.kind = EventKind::Result;
        if (auto num = extractPlistValueAfterKey(xml, "Number", "integer")) {
            try {
                ev.resultNumber = static_cast<int32_t>(std::stol(*num));
            } catch (...) {
                ev.resultNumber = -1;
            }
        }
    }
    return ev;
}

}  // namespace UsbmuxProtocol

// InputMath

namespace InputMath {

VirtualScreenPoint mapNormalizedToVirtualScreen(float normX, float normY,
                                                int32_t monitorLeft, int32_t monitorTop,
                                                int32_t monitorRight, int32_t monitorBottom,
                                                int32_t virtualLeft, int32_t virtualTop) {
    const float cx = std::clamp(normX, 0.0f, 1.0f);
    const float cy = std::clamp(normY, 0.0f, 1.0f);
    const int32_t width = std::max<int32_t>(1, monitorRight - monitorLeft);
    const int32_t height = std::max<int32_t>(1, monitorBottom - monitorTop);

    const int32_t maxDx = width > 1 ? width - 1 : 0;
    const int32_t maxDy = height > 1 ? height - 1 : 0;

    const int32_t screenX = monitorLeft + static_cast<int32_t>(std::lround(cx * static_cast<float>(maxDx)));
    const int32_t screenY = monitorTop + static_cast<int32_t>(std::lround(cy * static_cast<float>(maxDy)));

    return VirtualScreenPoint{screenX - virtualLeft, screenY - virtualTop};
}

PalmRejectionFilter::PalmRejectionFilter(uint64_t cooldownMs)
    : cooldownMs_(cooldownMs) {}

void PalmRejectionFilter::onPencilEvent(PenPhase phase, uint64_t nowMs) noexcept {
    hasPencilActivity_ = true;
    lastPencilActivityMs_ = nowMs;
    switch (phase) {
        case PenPhase::Hover:
        case PenPhase::Down:
        case PenPhase::Move:
            pencilActive_ = true;
            break;
        case PenPhase::Up:
            // Still hovering right after lifting tip; Leave ends active state.
            pencilActive_ = true;
            break;
        case PenPhase::Leave:
        case PenPhase::Cancel:
            pencilActive_ = false;
            break;
    }
}

bool PalmRejectionFilter::shouldAcceptTouch(uint64_t nowMs) const noexcept {
    if (pencilOnlyLock_) {
        return false;
    }
    if (pencilActive_) {
        return false;
    }
    if (hasPencilActivity_ && nowMs >= lastPencilActivityMs_ &&
        (nowMs - lastPencilActivityMs_) < cooldownMs_) {
        return false;
    }
    return true;
}

void PalmRejectionFilter::reset() noexcept {
    pencilActive_ = false;
    hasPencilActivity_ = false;
    lastPencilActivityMs_ = 0;
}

}  // namespace InputMath

}  // namespace ipadlink
