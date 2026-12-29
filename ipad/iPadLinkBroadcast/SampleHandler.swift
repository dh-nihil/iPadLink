import CoreAudio
import CoreMedia
import CoreVideo
import Foundation
import ImageIO
import ReplayKit
import VideoToolbox

// ReplayKit Broadcast Upload Extension (Mod 2: iPad -> Windows).
// Runs independently on loopback port 28491 (no App Group entitlement needed for free Apple IDs).
// Strictly enforces <50 MB RAM jetsam limit by dropping frames whenever an encode/send is in flight.
final class SampleHandler: RPBroadcastSampleHandler {
    private let server = UsbTcpServer(port: IPadLinkProtocol.portIpadToWin, maxPendingVideoSends: 1, label: "com.ipadlink.mod2")
    private var compressionSession: VTCompressionSession?
    private var encWidth: Int32 = 0
    private var encHeight: Int32 = 0
    private var lastConfigData: Data?
    private var seq: UInt32 = 1

    private let stateLock = NSLock()
    private var forceKeyFrame = true
    private var encodeInFlight = false
    private var currentOrientationPortrait = false
    private var lastSentW: UInt32 = 0
    private var lastSentH: UInt32 = 0

    override func broadcastStarted(withSetupInfo setupInfo: [String: NSObject]?) {
        server.onConnectionStateChanged = { [weak self] connected in
            guard let self = self, connected else { return }
            self.stateLock.lock()
            self.forceKeyFrame = true
            let cfg = self.lastConfigData
            let w = self.lastSentW
            let h = self.lastSentH
            self.stateLock.unlock()

            if let cfg = cfg, w > 0, h > 0 {
                let vc = IPadLinkProtocol.VideoConfigPayload(
                    codec: .hevc, fps: 60, width: w, height: h, extraData: cfg
                )
                let pkt = IPadLinkProtocol.encodePacket(
                    type: .videoConfig, flags: .codecHevc, seq: self.nextSeq(), payload: vc.encode()
                )
                self.server.send(pkt, droppable: false)
            }
        }

        server.onPacketReceived = { [weak self] pkt in
            guard let self = self else { return }
            switch pkt.header.type {
            case .requestIdr:
                self.stateLock.lock()
                self.forceKeyFrame = true
                self.stateLock.unlock()
            case .ping:
                if pkt.payload.count >= 8 {
                    let ts = pkt.payload.readUInt64LE(at: 0)
                    let pong = IPadLinkProtocol.encodePingPong(type: .pong, seq: self.nextSeq(), timestampUs: ts)
                    self.server.send(pong, droppable: false)
                }
            default:
                break
            }
        }

        server.start()
    }

    override func broadcastFinished() {
        server.stop()
        teardownEncoder()
    }

    override func processSampleBuffer(_ sampleBuffer: CMSampleBuffer, with sampleBufferType: RPSampleBufferType) {
        guard server.isConnected else { return }

        switch sampleBufferType {
        case .video:
            handleVideoSample(sampleBuffer)
        case .audioApp:
            handleAudioSample(sampleBuffer)
        case .audioMic:
            // Microphone intentionally excluded per design.
            break
        @unknown default:
            break
        }
    }

    private func nextSeq() -> UInt32 {
        stateLock.lock()
        let cur = seq
        seq &+= 1
        stateLock.unlock()
        return cur
    }

    private func handleVideoSample(_ sampleBuffer: CMSampleBuffer) {
        guard let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        // Jetsam <50 MB protection: drop immediately if previous encode hasn't completed.
        stateLock.lock()
        if encodeInFlight {
            stateLock.unlock()
            return
        }
        encodeInFlight = true
        let needKey = forceKeyFrame
        forceKeyFrame = false
        stateLock.unlock()

        let w = Int32(CVPixelBufferGetWidth(pixelBuffer))
        let h = Int32(CVPixelBufferGetHeight(pixelBuffer))
        // Even dimensions required for HEVC.
        let alignedW = w & ~1
        let alignedH = h & ~1
        guard alignedW >= 64, alignedH >= 64 else {
            stateLock.lock()
            encodeInFlight = false
            stateLock.unlock()
            return
        }

        var isPortrait = alignedH > alignedW
        if let rawOrient = CMGetAttachment(sampleBuffer, key: RPVideoSampleOrientationKey as CFString, attachmentModeOut: nil) as? NSNumber,
           let orient = CGImagePropertyOrientation(rawValue: rawOrient.uint32Value) {
            if orient == .left || orient == .right || orient == .leftMirrored || orient == .rightMirrored {
                isPortrait = alignedH > alignedW ? true : isPortrait
            }
        }

        if compressionSession == nil || encWidth != alignedW || encHeight != alignedH {
            setupEncoder(width: alignedW, height: alignedH)
        }

        guard let session = compressionSession else {
            stateLock.lock()
            encodeInFlight = false
            stateLock.unlock()
            return
        }

        stateLock.lock()
        currentOrientationPortrait = isPortrait
        stateLock.unlock()

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let frameProps: CFDictionary? = needKey
            ? ([kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary)
            : nil

        let status = VTCompressionSessionEncodeFrame(
            session,
            imageBuffer: pixelBuffer,
            presentationTimeStamp: pts,
            duration: .invalid,
            frameProperties: frameProps,
            infoFlagsOut: nil
        ) { [weak self] encStatus, _, encodedSample in
            guard let self = self else { return }
            defer {
                self.stateLock.lock()
                self.encodeInFlight = false
                self.stateLock.unlock()
            }
            guard encStatus == noErr, let sb = encodedSample else { return }
            self.emitEncodedFrame(sb)
        }

        if status != noErr {
            stateLock.lock()
            encodeInFlight = false
            stateLock.unlock()
        }
    }

    private func setupEncoder(width: Int32, height: Int32) {
        teardownEncoder()

        var session: VTCompressionSession?
        var encoderSpec: CFDictionary?
        if #available(iOS 17.4, *) {
            encoderSpec = [
                kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: true,
            ] as CFDictionary
        }
        let status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: width,
            height: height,
            codecType: kCMVideoCodecType_HEVC,
            encoderSpecification: encoderSpec,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: nil,
            refcon: nil,
            compressionSessionOut: &session
        )
        guard status == noErr, let s = session else { return }

        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: NSNumber(value: 60))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_MaxKeyFrameInterval, value: NSNumber(value: 120))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_MaxFrameDelayCount, value: NSNumber(value: 1))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_AverageBitRate, value: NSNumber(value: 30_000_000))
        VTSessionSetProperty(s, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_HEVC_Main_AutoLevel)
        VTCompressionSessionPrepareToEncodeFrames(s)

        compressionSession = s
        encWidth = width
        encHeight = height
        stateLock.lock()
        lastSentW = UInt32(width)
        lastSentH = UInt32(height)
        forceKeyFrame = true
        stateLock.unlock()
    }

    private func teardownEncoder() {
        if let s = compressionSession {
            VTCompressionSessionInvalidate(s)
            compressionSession = nil
        }
        encWidth = 0
        encHeight = 0
    }

    private func emitEncodedFrame(_ sampleBuffer: CMSampleBuffer) {
        var isKey = false
        if let arr = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false),
           CFArrayGetCount(arr) > 0 {
            let dict = unsafeBitCast(CFArrayGetValueAtIndex(arr, 0), to: CFDictionary.self)
            isKey = !CFDictionaryContainsKey(dict, Unmanaged.passUnretained(kCMSampleAttachmentKey_NotSync).toOpaque())
        }

        let converted = AnnexBConverter.sampleBufferToAnnexB(sampleBuffer, codec: .hevc, isKeyframe: isKey)
        guard !converted.data.isEmpty else { return }

        let w = UInt32(max(0, encWidth))
        let h = UInt32(max(0, encHeight))
        stateLock.lock()
        let portrait = currentOrientationPortrait || (h > w)
        if let cfg = converted.config {
            lastConfigData = cfg
        }
        stateLock.unlock()

        if isKey, let cfg = converted.config {
            let vc = IPadLinkProtocol.VideoConfigPayload(
                codec: .hevc, fps: 60, width: w, height: h, extraData: cfg
            )
            let cfgPkt = IPadLinkProtocol.encodePacket(
                type: .videoConfig, flags: .codecHevc, seq: nextSeq(), payload: vc.encode()
            )
            server.send(cfgPkt, droppable: false)
        }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let ptsUs = pts.isValid ? UInt64(max(0, CMTimeGetSeconds(pts) * 1_000_000.0)) : 0
        let fh = IPadLinkProtocol.VideoFrameHeader(
            ptsUs: ptsUs, width: w, height: h, codec: .hevc, orientation: portrait ? 1 : 0
        )

        var flags: IPadLinkProtocol.PacketFlags = [.codecHevc]
        if isKey { flags.insert(.keyframe) }
        if converted.config != nil { flags.insert(.configIncluded) }
        if portrait { flags.insert(.portrait) }

        let pkt = IPadLinkProtocol.encodeVideoFramePacket(flags: flags, seq: nextSeq(), header: fh, bitstream: converted.data)
        server.send(pkt, droppable: !isKey)
    }

    // Normalizes ReplayKit app audio (Big-Endian/Little-Endian Int16 or Float32) to 16-bit LE stereo PCM.
    private func handleAudioSample(_ sampleBuffer: CMSampleBuffer) {
        guard let fmtDesc = CMSampleBufferGetFormatDescription(sampleBuffer),
              let asbdPtr = CMAudioFormatDescriptionGetStreamBasicDescription(fmtDesc) else {
            return
        }
        let asbd = asbdPtr.pointee
        let channels = Int(asbd.mChannelsPerFrame)
        guard channels > 0 else { return }

        let isFloat = (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0
        let isBigEndian = (asbd.mFormatFlags & kAudioFormatFlagIsBigEndian) != 0
        let isNonInterleaved = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0
        let bits = Int(asbd.mBitsPerChannel)

        guard let blockBuf = CMSampleBufferGetDataBuffer(sampleBuffer) else { return }
        var totalLen = 0
        var dataPtr: UnsafeMutablePointer<Int8>?
        guard CMBlockBufferGetDataPointer(blockBuf, atOffset: 0, lengthAtOffsetOut: nil,
                                          totalLengthOut: &totalLen, dataPointerOut: &dataPtr) == noErr,
              let rawPtr = dataPtr, totalLen > 0 else {
            return
        }

        let numFrames = CMSampleBufferGetNumSamples(sampleBuffer)
        guard numFrames > 0 else { return }

        var pcmOut = Data(capacity: numFrames * 4)  // Stereo 16-bit LE

        func emitStereo(_ left: Int16, _ right: Int16) {
            pcmOut.appendLE(UInt16(bitPattern: left))
            pcmOut.appendLE(UInt16(bitPattern: right))
        }

        if !isFloat && bits == 16 {
            let bytesPerSample = 2
            let frameStep = isNonInterleaved ? bytesPerSample : bytesPerSample * channels
            let chOffset = isNonInterleaved ? (totalLen / channels) : bytesPerSample
            for i in 0..<numFrames {
                let lOff = i * frameStep
                let rOff = (channels >= 2) ? (lOff + chOffset) : lOff
                guard lOff + 2 <= totalLen, rOff + 2 <= totalLen else { break }

                let lRaw = rawPtr.advanced(by: lOff).withMemoryRebound(to: UInt16.self, capacity: 1) { $0.pointee }
                let rRaw = rawPtr.advanced(by: rOff).withMemoryRebound(to: UInt16.self, capacity: 1) { $0.pointee }
                let lSample = Int16(bitPattern: isBigEndian ? UInt16(bigEndian: lRaw) : UInt16(littleEndian: lRaw))
                let rSample = Int16(bitPattern: isBigEndian ? UInt16(bigEndian: rRaw) : UInt16(littleEndian: rRaw))
                emitStereo(lSample, rSample)
            }
        } else if isFloat && bits == 32 {
            let bytesPerSample = 4
            let frameStep = isNonInterleaved ? bytesPerSample : bytesPerSample * channels
            let chOffset = isNonInterleaved ? (totalLen / channels) : bytesPerSample
            for i in 0..<numFrames {
                let lOff = i * frameStep
                let rOff = (channels >= 2) ? (lOff + chOffset) : lOff
                guard lOff + 4 <= totalLen, rOff + 4 <= totalLen else { break }

                let lBits = rawPtr.advanced(by: lOff).withMemoryRebound(to: UInt32.self, capacity: 1) { $0.pointee }
                let rBits = rawPtr.advanced(by: rOff).withMemoryRebound(to: UInt32.self, capacity: 1) { $0.pointee }
                let lF = Float(bitPattern: isBigEndian ? UInt32(bigEndian: lBits) : UInt32(littleEndian: lBits))
                let rF = Float(bitPattern: isBigEndian ? UInt32(bigEndian: rBits) : UInt32(littleEndian: rBits))
                let lSample = Int16(max(-32768.0, min(32767.0, (lF * 32767.0).rounded())))
                let rSample = Int16(max(-32768.0, min(32767.0, (rF * 32767.0).rounded())))
                emitStereo(lSample, rSample)
            }
        } else {
            return
        }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let ptsUs = pts.isValid ? UInt64(max(0, CMTimeGetSeconds(pts) * 1_000_000.0)) : 0
        let ah = IPadLinkProtocol.AudioFrameHeader(
            ptsUs: ptsUs,
            sampleRate: UInt32(asbd.mSampleRate.rounded()),
            channels: 2,
            bitsPerSample: 16
        )
        let pkt = IPadLinkProtocol.encodeAudioFramePacket(seq: nextSeq(), header: ah, pcm: pcmOut)
        server.send(pkt, droppable: true)
    }
}
