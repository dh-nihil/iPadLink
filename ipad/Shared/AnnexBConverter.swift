import CoreMedia
import Foundation

enum AnnexBConverter {
    private static let startCode4: [UInt8] = [0x00, 0x00, 0x00, 0x01]

    static func splitNalus(from data: Data) -> [Data] {
        let bytes = [UInt8](data)
        var nalus: [Data] = []
        var i = 0
        var nalStart: Int?

        while i + 3 <= bytes.count {
            let isSc3 = bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1
            let isSc4 = i + 4 <= bytes.count && bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 0 && bytes[i + 3] == 1
            if isSc4 || isSc3 {
                if let start = nalStart, i > start {
                    nalus.append(Data(bytes[start..<i]))
                }
                let scLen = isSc4 ? 4 : 3
                nalStart = i + scLen
                i += scLen
            } else {
                i += 1
            }
        }
        if let start = nalStart, bytes.count > start {
            nalus.append(Data(bytes[start..<bytes.count]))
        }
        return nalus
    }

    static func nalUnitType(codec: IPadLinkProtocol.VideoCodec, nal: Data) -> UInt8 {
        guard let first = nal.first else { return 0xFF }
        switch codec {
        case .hevc: return (first >> 1) & 0x3F
        case .h264: return first & 0x1F
        }
    }

    static func extractParameterSets(codec: IPadLinkProtocol.VideoCodec, annexB: Data)
        -> (vps: [Data], sps: [Data], pps: [Data]) {
        var vps: [Data] = []
        var sps: [Data] = []
        var pps: [Data] = []
        for nal in splitNalus(from: annexB) {
            let t = nalUnitType(codec: codec, nal: nal)
            switch codec {
            case .hevc:
                if t == 32 { vps.append(nal) }
                else if t == 33 { sps.append(nal) }
                else if t == 34 { pps.append(nal) }
            case .h264:
                if t == 7 { sps.append(nal) }
                else if t == 8 { pps.append(nal) }
            }
        }
        return (vps, sps, pps)
    }

    static func createFormatDescription(codec: IPadLinkProtocol.VideoCodec,
                                        vps: [Data], sps: [Data], pps: [Data]) -> CMVideoFormatDescription? {
        var formatDesc: CMVideoFormatDescription?
        let sets: [Data]
        switch codec {
        case .hevc:
            guard !vps.isEmpty, !sps.isEmpty, !pps.isEmpty else { return nil }
            sets = [vps[0], sps[0], pps[0]]
        case .h264:
            guard !sps.isEmpty, !pps.isEmpty else { return nil }
            sets = [sps[0], pps[0]]
        }

        let status = sets.withUnsafeBufferPointer { _ -> OSStatus in
            var pointers: [UnsafePointer<UInt8>] = []
            var sizes: [Int] = []
            pointers.reserveCapacity(sets.count)
            sizes.reserveCapacity(sets.count)

            func recurse(_ idx: Int) -> OSStatus {
                if idx == sets.count {
                    return pointers.withUnsafeBufferPointer { ptrBuf in
                        sizes.withUnsafeBufferPointer { sizeBuf in
                            switch codec {
                            case .hevc:
                                return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                                    allocator: kCFAllocatorDefault,
                                    parameterSetCount: sets.count,
                                    parameterSetPointers: ptrBuf.baseAddress!,
                                    parameterSetSizes: sizeBuf.baseAddress!,
                                    nalUnitHeaderLength: 4,
                                    extensions: nil,
                                    formatDescriptionOut: &formatDesc
                                )
                            case .h264:
                                return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                                    allocator: kCFAllocatorDefault,
                                    parameterSetCount: sets.count,
                                    parameterSetPointers: ptrBuf.baseAddress!,
                                    parameterSetSizes: sizeBuf.baseAddress!,
                                    nalUnitHeaderLength: 4,
                                    formatDescriptionOut: &formatDesc
                                )
                            }
                        }
                    }
                }
                return sets[idx].withUnsafeBytes { raw in
                    guard let base = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                        return -1
                    }
                    pointers.append(base)
                    sizes.append(raw.count)
                    return recurse(idx + 1)
                }
            }
            return recurse(0)
        }
        return status == noErr ? formatDesc : nil
    }

    static func annexBToLengthPrefixed(_ annexB: Data, skipParameterSets: Bool, codec: IPadLinkProtocol.VideoCodec) -> Data {
        var out = Data(capacity: annexB.count + 16)
        for nal in splitNalus(from: annexB) {
            if skipParameterSets {
                let t = nalUnitType(codec: codec, nal: nal)
                if codec == .hevc && (t == 32 || t == 33 || t == 34) { continue }
                if codec == .h264 && (t == 7 || t == 8) { continue }
            }
            var lenBE = UInt32(nal.count).bigEndian
            Swift.withUnsafeBytes(of: &lenBE) { out.append(contentsOf: $0) }
            out.append(nal)
        }
        return out
    }

    // Converts a VTCompressionSession CMSampleBuffer (HVCC/AVCC) into Annex-B Data.
    static func sampleBufferToAnnexB(_ sampleBuffer: CMSampleBuffer,
                                     codec: IPadLinkProtocol.VideoCodec,
                                     isKeyframe: Bool) -> (data: Data, config: Data?) {
        var result = Data()
        var configData: Data?

        if isKeyframe, let fmt = CMSampleBufferGetFormatDescription(sampleBuffer) {
            var psCount = 0
            switch codec {
            case .hevc:
                CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                    fmt, parameterSetIndex: 0, parameterSetPointerOut: nil,
                    parameterSetSizeOut: nil, parameterSetCountOut: &psCount, nalUnitHeaderLengthOut: nil)
            case .h264:
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    fmt, parameterSetIndex: 0, parameterSetPointerOut: nil,
                    parameterSetSizeOut: nil, parameterSetCountOut: &psCount, nalUnitHeaderLengthOut: nil)
            }

            var cfg = Data()
            for idx in 0..<psCount {
                var ptr: UnsafePointer<UInt8>?
                var size = 0
                let st: OSStatus
                switch codec {
                case .hevc:
                    st = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                        fmt, parameterSetIndex: idx, parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil)
                case .h264:
                    st = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                        fmt, parameterSetIndex: idx, parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil)
                }
                if st == noErr, let p = ptr, size > 0 {
                    cfg.append(contentsOf: startCode4)
                    cfg.append(p, count: size)
                }
            }
            if !cfg.isEmpty {
                configData = cfg
                result.append(cfg)
            }
        }

        guard let blockBuffer = CMSampleBufferGetDataBuffer(sampleBuffer) else {
            return (result, configData)
        }
        var totalLen = 0
        var dataPtr: UnsafeMutablePointer<Int8>?
        guard CMBlockBufferGetDataPointer(blockBuffer, atOffset: 0, lengthAtOffsetOut: nil,
                                          totalLengthOut: &totalLen, dataPointerOut: &dataPtr) == noErr,
              let base = dataPtr, totalLen > 4 else {
            return (result, configData)
        }

        var offset = 0
        while offset + 4 <= totalLen {
            let b0 = UInt32(UInt8(bitPattern: base[offset]))
            let b1 = UInt32(UInt8(bitPattern: base[offset + 1]))
            let b2 = UInt32(UInt8(bitPattern: base[offset + 2]))
            let b3 = UInt32(UInt8(bitPattern: base[offset + 3]))
            let nalLen = Int((b0 << 24) | (b1 << 16) | (b2 << 8) | b3)
            offset += 4
            guard nalLen > 0, offset + nalLen <= totalLen else { break }
            result.append(contentsOf: startCode4)
            base.advanced(by: offset).withMemoryRebound(to: UInt8.self, capacity: nalLen) {
                result.append($0, count: nalLen)
            }
            offset += nalLen
        }
        return (result, configData)
    }
}
