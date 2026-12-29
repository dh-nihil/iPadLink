import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

final class VideoDecoder {
    var onFrameDecoded: ((CVPixelBuffer, Bool) -> Void)?
    var onRequestIdr: (() -> Void)?

    private var session: VTDecompressionSession?
    private var formatDesc: CMVideoFormatDescription?
    private var currentCodec: IPadLinkProtocol.VideoCodec = .hevc
    private var vps: [Data] = []
    private var sps: [Data] = []
    private var pps: [Data] = []
    private let decodeQueue = DispatchQueue(label: "com.ipadlink.vtdec", qos: .userInteractive)

    deinit {
        invalidate()
    }

    func configure(codec: IPadLinkProtocol.VideoCodec, extraData: Data) {
        decodeQueue.sync {
            let ps = AnnexBConverter.extractParameterSets(codec: codec, annexB: extraData)
            if codec != currentCodec {
                vps.removeAll()
                sps.removeAll()
                pps.removeAll()
                currentCodec = codec
            }
            if !ps.vps.isEmpty { vps = ps.vps }
            if !ps.sps.isEmpty { sps = ps.sps }
            if !ps.pps.isEmpty { pps = ps.pps }
            rebuildSessionLocked()
        }
    }

    func decode(codec: IPadLinkProtocol.VideoCodec, annexB: Data, ptsUs: UInt64, isKeyframe: Bool) {
        decodeQueue.async { [weak self] in
            guard let self = self else { return }

            let ps = AnnexBConverter.extractParameterSets(codec: codec, annexB: annexB)
            let paramsChanged = (!ps.vps.isEmpty && ps.vps != self.vps) ||
                                (!ps.sps.isEmpty && ps.sps != self.sps) ||
                                (!ps.pps.isEmpty && ps.pps != self.pps) ||
                                codec != self.currentCodec

            if paramsChanged {
                self.currentCodec = codec
                if !ps.vps.isEmpty { self.vps = ps.vps }
                if !ps.sps.isEmpty { self.sps = ps.sps }
                if !ps.pps.isEmpty { self.pps = ps.pps }
                self.rebuildSessionLocked()
            }

            guard let session = self.session, let fmt = self.formatDesc else {
                self.onRequestIdr?()
                return
            }

            let lengthPrefixed = AnnexBConverter.annexBToLengthPrefixed(annexB, skipParameterSets: true, codec: codec)
            guard !lengthPrefixed.isEmpty else { return }

            var blockBuffer: CMBlockBuffer?
            let dataCount = lengthPrefixed.count
            let blockStatus = CMBlockBufferCreateWithMemoryBlock(
                allocator: kCFAllocatorDefault,
                memoryBlock: nil,
                blockLength: dataCount,
                blockAllocator: kCFAllocatorDefault,
                customBlockSource: nil,
                offsetToData: 0,
                dataLength: dataCount,
                flags: 0,
                blockBufferOut: &blockBuffer
            )
            guard blockStatus == noErr, let bb = blockBuffer else { return }

            let copyStatus = lengthPrefixed.withUnsafeBytes { raw -> OSStatus in
                guard let addr = raw.baseAddress else { return -1 }
                return CMBlockBufferReplaceDataBytes(
                    with: addr, blockBuffer: bb, offsetIntoDestination: 0, dataLength: dataCount
                )
            }
            guard copyStatus == noErr else { return }

            var timing = CMSampleTimingInfo(
                duration: .invalid,
                presentationTimeStamp: CMTime(value: Int64(ptsUs), timescale: 1_000_000),
                decodeTimeStamp: .invalid
            )
            var sampleSize = dataCount
            var sampleBuffer: CMSampleBuffer?
            let sbStatus = CMSampleBufferCreateReady(
                allocator: kCFAllocatorDefault,
                dataBuffer: bb,
                formatDescription: fmt,
                sampleCount: 1,
                sampleTimingEntryCount: 1,
                sampleTimingArray: &timing,
                sampleSizeEntryCount: 1,
                sampleSizeArray: &sampleSize,
                sampleBufferOut: &sampleBuffer
            )
            guard sbStatus == noErr, let sb = sampleBuffer else { return }

            if isKeyframe, let arr = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: true),
               CFArrayGetCount(arr) > 0 {
                let dict = unsafeBitCast(CFArrayGetValueAtIndex(arr, 0), to: CFMutableDictionary.self)
                CFDictionarySetValue(
                    dict,
                    Unmanaged.passUnretained(kCMSampleAttachmentKey_NotSync).toOpaque(),
                    Unmanaged.passUnretained(kCFBooleanFalse).toOpaque()
                )
            }

            var flagsOut: VTDecodeInfoFlags = []
            let status = VTDecompressionSessionDecodeFrame(
                session,
                sampleBuffer: sb,
                flags: [._EnableAsynchronousDecompression],
                infoFlagsOut: &flagsOut
            ) { [weak self] decStatus, _, imageBuffer, _, _ in
                guard decStatus == noErr, let pb = imageBuffer else {
                    self?.onRequestIdr?()
                    return
                }
                self?.onFrameDecoded?(pb, false)
            }

            if status != noErr {
                self.onRequestIdr?()
            }
        }
    }

    func invalidate() {
        decodeQueue.sync {
            if let s = session {
                VTDecompressionSessionInvalidate(s)
                session = nil
            }
            formatDesc = nil
        }
    }

    private func rebuildSessionLocked() {
        if let s = session {
            VTDecompressionSessionInvalidate(s)
            session = nil
        }
        formatDesc = nil

        guard let fmt = AnnexBConverter.createFormatDescription(
            codec: currentCodec, vps: vps, sps: sps, pps: pps
        ) else {
            return
        }
        formatDesc = fmt

        let pixelAttrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferMetalCompatibilityKey: true,
        ]
        let decoderSpec: [CFString: Any] = [
            kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: true,
        ]

        var newSession: VTDecompressionSession?
        let status = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: fmt,
            decoderSpecification: decoderSpec as CFDictionary,
            imageBufferAttributes: pixelAttrs as CFDictionary,
            outputCallback: nil,
            decompressionSessionOut: &newSession
        )
        if status == noErr, let s = newSession {
            VTSessionSetProperty(s, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
            session = s
        }
    }
}
