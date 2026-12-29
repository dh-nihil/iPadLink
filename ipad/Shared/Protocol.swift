import Foundation

enum IPadLinkProtocol {
    static let protocolMagic: UInt32 = 0x49504C4B  // "IPLK"
    static let protocolVersion: UInt16 = 1
    static let portWinToIpad: UInt16 = 28490
    static let portIpadToWin: UInt16 = 28491
    static let maxPayloadSize: UInt32 = 16 * 1024 * 1024
    static let headerSize: Int = 16

    enum PacketType: UInt16 {
        case hello = 0x0001
        case videoConfig = 0x0002
        case videoFrame = 0x0003
        case audioFrame = 0x0004
        case inputPen = 0x0010
        case inputTouch = 0x0011
        case inputPencilAction = 0x0012
        case settingsSync = 0x0020
        case requestIdr = 0x0030
        case ping = 0x0040
        case pong = 0x0041
    }

    struct PacketFlags: OptionSet {
        let rawValue: UInt16
        static let none = PacketFlags([])
        static let keyframe = PacketFlags(rawValue: 0x0001)
        static let configIncluded = PacketFlags(rawValue: 0x0002)
        static let codecHevc = PacketFlags(rawValue: 0x0004)
        static let codecH264 = PacketFlags(rawValue: 0x0008)
        static let portrait = PacketFlags(rawValue: 0x0010)
    }

    enum EndpointRole: UInt8 {
        case unknown = 0
        case windowsHost = 1
        case iPadDisplay = 2
        case iPadBroadcast = 3
    }

    enum VideoCodec: UInt8 {
        case hevc = 1
        case h264 = 2
    }

    enum QualityPreset: UInt8 {
        case retina = 0
        case balanced = 1
        case fast = 2
    }

    enum InputMode: UInt8 {
        case windowsInk = 0
        case mouse = 1
    }

    enum SqueezeAction: UInt8 {
        case rightClick = 0
        case undoCtrlZ = 1
        case toggleEraser = 2
    }

    enum OrientationLock: UInt8 {
        case landscape = 0
        case auto = 1
        case portrait = 2
    }

    enum PenPhase: UInt8 {
        case hover = 0
        case down = 1
        case move = 2
        case up = 3
        case leave = 4
        case cancel = 5
    }

    struct PenFlags: OptionSet {
        let rawValue: UInt8
        static let none = PenFlags([])
        static let eraser = PenFlags(rawValue: 0x01)
        static let barrelButton = PenFlags(rawValue: 0x02)
        static let inverted = PenFlags(rawValue: 0x04)
        static let inRange = PenFlags(rawValue: 0x08)
    }

    enum TouchGesture: UInt8 {
        case tapDown = 0
        case tapMove = 1
        case tapUp = 2
        case rightClick = 3
        case scroll = 4
        case pinchZoom = 5
    }

    enum PencilActionType: UInt8 {
        case doubleTap = 1
        case squeeze = 2
    }

    struct PacketHeader {
        let magic: UInt32
        let type: PacketType
        let flags: PacketFlags
        let payloadSize: UInt32
        let seq: UInt32
    }

    struct Packet {
        let header: PacketHeader
        let payload: Data
    }

    struct HelloPayload {
        var version: UInt16 = IPadLinkProtocol.protocolVersion
        var role: EndpointRole
        var preferredCodec: VideoCodec = .hevc
        var nativeWidth: UInt32
        var nativeHeight: UInt32
        var refreshHz: UInt16 = 60
        var supportsHevc: UInt8 = 1
        var supportsPencilPro: UInt8 = 0
        var deviceName: String

        func encode() -> Data {
            var d = Data(capacity: 48)
            d.appendLE(version)
            d.append(role.rawValue)
            d.append(preferredCodec.rawValue)
            d.appendLE(nativeWidth)
            d.appendLE(nativeHeight)
            d.appendLE(refreshHz)
            d.append(supportsHevc)
            d.append(supportsPencilPro)
            var nameBytes = Array(deviceName.utf8.prefix(31))
            while nameBytes.count < 32 {
                nameBytes.append(0)
            }
            d.append(contentsOf: nameBytes)
            return d
        }
    }

    struct VideoConfigPayload {
        let codec: VideoCodec
        let fps: UInt16
        let width: UInt32
        let height: UInt32
        let extraData: Data

        func encode() -> Data {
            var d = Data(capacity: 16 + extraData.count)
            d.append(codec.rawValue)
            d.append(0)
            d.appendLE(fps)
            d.appendLE(width)
            d.appendLE(height)
            d.appendLE(UInt32(extraData.count))
            d.append(extraData)
            return d
        }

        static func decode(_ data: Data) -> VideoConfigPayload? {
            guard data.count >= 16,
                  let codec = VideoCodec(rawValue: data[data.startIndex]) else {
                return nil
            }
            let fps = data.readUInt16LE(at: 2)
            let w = data.readUInt32LE(at: 4)
            let h = data.readUInt32LE(at: 8)
            let extraSize = Int(data.readUInt32LE(at: 12))
            guard extraSize <= data.count - 16 else {
                return nil
            }
            let start = data.index(data.startIndex, offsetBy: 16)
            let end = data.index(start, offsetBy: extraSize)
            return VideoConfigPayload(codec: codec, fps: fps, width: w, height: h, extraData: Data(data[start..<end]))
        }
    }

    struct VideoFrameHeader {
        static let size = 20
        let ptsUs: UInt64
        let width: UInt32
        let height: UInt32
        let codec: VideoCodec
        let orientation: UInt8  // 0 = Landscape, 1 = Portrait

        func encode() -> Data {
            var d = Data(capacity: Self.size)
            d.appendLE(ptsUs)
            d.appendLE(width)
            d.appendLE(height)
            d.append(codec.rawValue)
            d.append(orientation)
            d.appendLE(UInt16(0))
            return d
        }

        static func decode(_ data: Data) -> VideoFrameHeader? {
            guard data.count >= size,
                  let codec = VideoCodec(rawValue: data[data.startIndex + 16]) else {
                return nil
            }
            return VideoFrameHeader(
                ptsUs: data.readUInt64LE(at: 0),
                width: data.readUInt32LE(at: 8),
                height: data.readUInt32LE(at: 12),
                codec: codec,
                orientation: data[data.startIndex + 17]
            )
        }
    }

    struct AudioFrameHeader {
        static let size = 16
        let ptsUs: UInt64
        let sampleRate: UInt32
        let channels: UInt16
        let bitsPerSample: UInt16

        func encode() -> Data {
            var d = Data(capacity: Self.size)
            d.appendLE(ptsUs)
            d.appendLE(sampleRate)
            d.appendLE(channels)
            d.appendLE(bitsPerSample)
            return d
        }
    }

    struct InputPenPayload {
        let normX: Float
        let normY: Float
        let pressure: UInt16
        let tiltX: Int16
        let tiltY: Int16
        let rotation: UInt16
        let phase: PenPhase
        let flags: PenFlags

        func encode() -> Data {
            var d = Data(capacity: 20)
            d.appendFloatLE(normX)
            d.appendFloatLE(normY)
            d.appendLE(pressure)
            d.appendLE(UInt16(bitPattern: tiltX))
            d.appendLE(UInt16(bitPattern: tiltY))
            d.appendLE(rotation)
            d.append(phase.rawValue)
            d.append(flags.rawValue)
            d.appendLE(UInt16(0))
            return d
        }
    }

    struct InputTouchPayload {
        let normX: Float
        let normY: Float
        let deltaX: Float
        let deltaY: Float
        let gesture: TouchGesture
        let pointerCount: UInt8

        func encode() -> Data {
            var d = Data(capacity: 20)
            d.appendFloatLE(normX)
            d.appendFloatLE(normY)
            d.appendFloatLE(deltaX)
            d.appendFloatLE(deltaY)
            d.append(gesture.rawValue)
            d.append(pointerCount)
            d.appendLE(UInt16(0))
            return d
        }
    }

    struct InputPencilActionPayload {
        let action: PencilActionType
        let state: UInt8

        func encode() -> Data {
            var d = Data(capacity: 4)
            d.append(action.rawValue)
            d.append(state)
            d.appendLE(UInt16(0))
            return d
        }
    }

    struct SettingsSyncPayload {
        var qualityPreset: QualityPreset = .retina
        var codec: VideoCodec = .hevc
        var inputMode: InputMode = .windowsInk
        var squeezeAction: SqueezeAction = .rightClick
        var orientationLock: OrientationLock = .landscape
        var pencilOnlyLock: Bool = false
        var showHud: Bool = true
        var bitrateKbps: UInt32 = 45000

        func encode() -> Data {
            var d = Data(capacity: 12)
            d.append(qualityPreset.rawValue)
            d.append(codec.rawValue)
            d.append(inputMode.rawValue)
            d.append(squeezeAction.rawValue)
            d.append(orientationLock.rawValue)
            d.append(pencilOnlyLock ? 1 : 0)
            d.append(showHud ? 1 : 0)
            d.append(0)
            d.appendLE(bitrateKbps)
            return d
        }

        static func decode(_ data: Data) -> SettingsSyncPayload? {
            guard data.count >= 12 else { return nil }
            let i = data.startIndex
            return SettingsSyncPayload(
                qualityPreset: QualityPreset(rawValue: data[i]) ?? .retina,
                codec: VideoCodec(rawValue: data[i + 1]) ?? .hevc,
                inputMode: InputMode(rawValue: data[i + 2]) ?? .windowsInk,
                squeezeAction: SqueezeAction(rawValue: data[i + 3]) ?? .rightClick,
                orientationLock: OrientationLock(rawValue: data[i + 4]) ?? .landscape,
                pencilOnlyLock: data[i + 5] != 0,
                showHud: data[i + 6] != 0,
                bitrateKbps: data.readUInt32LE(at: 8)
            )
        }
    }

    static func encodePacket(type: PacketType, flags: PacketFlags = .none, seq: UInt32, payload: Data) -> Data {
        var out = Data(capacity: headerSize + payload.count)
        out.appendLE(protocolMagic)
        out.appendLE(type.rawValue)
        out.appendLE(flags.rawValue)
        out.appendLE(UInt32(payload.count))
        out.appendLE(seq)
        out.append(payload)
        return out
    }

    static func encodeVideoFramePacket(flags: PacketFlags, seq: UInt32, header: VideoFrameHeader, bitstream: Data) -> Data {
        let payloadLen = VideoFrameHeader.size + bitstream.count
        var out = Data(capacity: IPadLinkProtocol.headerSize + payloadLen)
        out.appendLE(protocolMagic)
        out.appendLE(PacketType.videoFrame.rawValue)
        out.appendLE(flags.rawValue)
        out.appendLE(UInt32(payloadLen))
        out.appendLE(seq)
        out.append(header.encode())
        out.append(bitstream)
        return out
    }

    static func encodeAudioFramePacket(seq: UInt32, header: AudioFrameHeader, pcm: Data) -> Data {
        let payloadLen = AudioFrameHeader.size + pcm.count
        var out = Data(capacity: IPadLinkProtocol.headerSize + payloadLen)
        out.appendLE(protocolMagic)
        out.appendLE(PacketType.audioFrame.rawValue)
        out.appendLE(PacketFlags.none.rawValue)
        out.appendLE(UInt32(payloadLen))
        out.appendLE(seq)
        out.append(header.encode())
        out.append(pcm)
        return out
    }

    static func encodePingPong(type: PacketType, seq: UInt32, timestampUs: UInt64) -> Data {
        var p = Data(capacity: 8)
        p.appendLE(timestampUs)
        return encodePacket(type: type, seq: seq, payload: p)
    }

    final class FrameReader {
        private var buffer = Data()
        private var readOffset = 0

        func push(_ chunk: Data) -> (packets: [Packet], error: Bool) {
            if !chunk.isEmpty {
                if readOffset == buffer.count {
                    buffer.removeAll(keepingCapacity: true)
                    readOffset = 0
                }
                buffer.append(chunk)
            }

            var out: [Packet] = []
            while buffer.count - readOffset >= headerSize {
                let magic = buffer.readUInt32LE(at: readOffset)
                guard magic == protocolMagic else {
                    reset()
                    return ([], true)
                }
                let typeRaw = buffer.readUInt16LE(at: readOffset + 4)
                let flagsRaw = buffer.readUInt16LE(at: readOffset + 6)
                let payloadSize = buffer.readUInt32LE(at: readOffset + 8)
                let seq = buffer.readUInt32LE(at: readOffset + 12)

                guard payloadSize <= maxPayloadSize else {
                    reset()
                    return ([], true)
                }

                let totalSize = headerSize + Int(payloadSize)
                guard buffer.count - readOffset >= totalSize else {
                    break
                }

                let pStart = buffer.index(buffer.startIndex, offsetBy: readOffset + headerSize)
                let pEnd = buffer.index(pStart, offsetBy: Int(payloadSize))
                if let type = PacketType(rawValue: typeRaw) {
                    let hdr = PacketHeader(
                        magic: magic,
                        type: type,
                        flags: PacketFlags(rawValue: flagsRaw),
                        payloadSize: payloadSize,
                        seq: seq
                    )
                    out.append(Packet(header: hdr, payload: Data(buffer[pStart..<pEnd])))
                }
                readOffset += totalSize
            }

            if readOffset == buffer.count {
                buffer.removeAll(keepingCapacity: true)
                readOffset = 0
            } else if readOffset > 65536 || readOffset > buffer.count / 2 {
                buffer = Data(buffer.dropFirst(readOffset))
                readOffset = 0
            }
            return (out, false)
        }

        func reset() {
            buffer.removeAll(keepingCapacity: false)
            readOffset = 0
        }
    }
}

extension Data {
    mutating func appendLE(_ value: UInt16) {
        var v = value.littleEndian
        Swift.withUnsafeBytes(of: &v) { append(contentsOf: $0) }
    }

    mutating func appendLE(_ value: UInt32) {
        var v = value.littleEndian
        Swift.withUnsafeBytes(of: &v) { append(contentsOf: $0) }
    }

    mutating func appendLE(_ value: UInt64) {
        var v = value.littleEndian
        Swift.withUnsafeBytes(of: &v) { append(contentsOf: $0) }
    }

    mutating func appendFloatLE(_ value: Float) {
        appendLE(value.bitPattern)
    }

    func readUInt16LE(at offset: Int) -> UInt16 {
        let i = startIndex + offset
        return UInt16(self[i]) | (UInt16(self[i + 1]) << 8)
    }

    func readUInt32LE(at offset: Int) -> UInt32 {
        let i = startIndex + offset
        return UInt32(self[i]) |
            (UInt32(self[i + 1]) << 8) |
            (UInt32(self[i + 2]) << 16) |
            (UInt32(self[i + 3]) << 24)
    }

    func readUInt64LE(at offset: Int) -> UInt64 {
        var val: UInt64 = 0
        let base = startIndex + offset
        for shift in 0..<8 {
            val |= UInt64(self[base + shift]) << UInt64(shift * 8)
        }
        return val
    }
}
