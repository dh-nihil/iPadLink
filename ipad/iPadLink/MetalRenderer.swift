import CoreVideo
import Metal
import QuartzCore
import UIKit

final class MetalRenderer {
    struct RenderUniforms {
        var scale: SIMD2<Float>
        var fullRange: Int32
        var pad: Int32 = 0
    }

    private let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private let pipelineState: MTLRenderPipelineState
    private var textureCache: CVMetalTextureCache?
    private let metalLayer: CAMetalLayer
    private let renderLock = NSLock()
    private var latestPixelBuffer: CVPixelBuffer?
    private var latestFullRange = false

    init?(metalLayer: CAMetalLayer) {
        guard let dev = MTLCreateSystemDefaultDevice(),
              let queue = dev.makeCommandQueue(),
              let library = dev.makeDefaultLibrary(),
              let vertFn = library.makeFunction(name: "vertexFullscreen"),
              let fragFn = library.makeFunction(name: "fragmentNV12") else {
            return nil
        }

        self.device = dev
        self.commandQueue = queue
        self.metalLayer = metalLayer

        metalLayer.device = dev
        metalLayer.pixelFormat = .bgra8Unorm
        metalLayer.framebufferOnly = true
        metalLayer.presentsWithTransaction = false
        metalLayer.allowsNextDrawableTimeout = false

        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = vertFn
        desc.fragmentFunction = fragFn
        desc.colorAttachments[0].pixelFormat = .bgra8Unorm
        guard let pso = try? dev.makeRenderPipelineState(descriptor: desc) else {
            return nil
        }
        self.pipelineState = pso

        var cache: CVMetalTextureCache?
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, dev, nil, &cache)
        self.textureCache = cache
    }

    func updateDrawableSize(_ size: CGSize, scale: CGFloat) {
        let w = max(1, size.width * scale)
        let h = max(1, size.height * scale)
        metalLayer.drawableSize = CGSize(width: w, height: h)
        metalLayer.contentsScale = scale
    }

    // Zero-copy GPU presentation from VideoToolbox CVPixelBuffer (NV12 bi-planar).
    func display(pixelBuffer: CVPixelBuffer, fullRange: Bool = false) {
        renderLock.lock()
        latestPixelBuffer = pixelBuffer
        latestFullRange = fullRange
        renderLock.unlock()
        renderLatest()
    }

    func renderLatest() {
        renderLock.lock()
        guard let pb = latestPixelBuffer else {
            renderLock.unlock()
            return
        }
        let fullRange = latestFullRange
        renderLock.unlock()

        guard let cache = textureCache,
              let drawable = metalLayer.nextDrawable() else {
            return
        }

        let srcW = CVPixelBufferGetWidth(pb)
        let srcH = CVPixelBufferGetHeight(pb)
        guard srcW > 0, srcH > 0 else { return }

        var yCvTex: CVMetalTexture?
        var uvCvTex: CVMetalTexture?
        guard CVMetalTextureCacheCreateTextureFromImage(
                  kCFAllocatorDefault, cache, pb, nil, .r8Unorm, srcW, srcH, 0, &yCvTex) == kCVReturnSuccess,
              CVMetalTextureCacheCreateTextureFromImage(
                  kCFAllocatorDefault, cache, pb, nil, .rg8Unorm, srcW / 2, srcH / 2, 1, &uvCvTex) == kCVReturnSuccess,
              let yTexRef = yCvTex, let uvTexRef = uvCvTex,
              let yTex = CVMetalTextureGetTexture(yTexRef),
              let uvTex = CVMetalTextureGetTexture(uvTexRef) else {
            return
        }

        // Aspect-fit scaling so image never stretches.
        let dstW = max(1.0, Float(metalLayer.drawableSize.width))
        let dstH = max(1.0, Float(metalLayer.drawableSize.height))
        let srcAspect = Float(srcW) / Float(srcH)
        let dstAspect = dstW / dstH
        var scale = SIMD2<Float>(1.0, 1.0)
        if dstAspect > srcAspect {
            scale.x = srcAspect / dstAspect
        } else {
            scale.y = dstAspect / srcAspect
        }
        var uniforms = RenderUniforms(scale: scale, fullRange: fullRange ? 1 : 0)

        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = drawable.texture
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        pass.colorAttachments[0].storeAction = .store

        guard let cmdBuf = commandQueue.makeCommandBuffer(),
              let enc = cmdBuf.makeRenderCommandEncoder(descriptor: pass) else {
            return
        }
        enc.setRenderPipelineState(pipelineState)
        enc.setVertexBytes(&uniforms, length: MemoryLayout<RenderUniforms>.stride, index: 0)
        enc.setFragmentBytes(&uniforms, length: MemoryLayout<RenderUniforms>.stride, index: 0)
        enc.setFragmentTexture(yTex, index: 0)
        enc.setFragmentTexture(uvTex, index: 1)
        enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
        enc.endEncoding()

        cmdBuf.present(drawable)
        cmdBuf.commit()
    }

    func flush() {
        if let cache = textureCache {
            CVMetalTextureCacheFlush(cache, 0)
        }
    }
}
