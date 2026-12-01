import CoreVideo
import Metal
import MetalPerformanceShaders
import QuartzCore

final class MetalRenderer {
    let layer = CAMetalLayer()
    let deviceName: String
    private let queue: MTLCommandQueue
    private let cache: CVMetalTextureCache
    private let scaler: MPSImageBilinearScale
    private var texture: CVMetalTexture?

    init?() {
        guard let device = MTLCreateSystemDefaultDevice(), MPSSupportsMTLDevice(device),
              let queue = device.makeCommandQueue()
        else {
            return nil
        }
        var cache: CVMetalTextureCache?
        guard CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device, nil, &cache) == kCVReturnSuccess, let cache else {
            return nil
        }
        self.queue = queue
        self.cache = cache
        scaler = MPSImageBilinearScale(device: device)
        deviceName = device.name
        layer.device = device
        layer.pixelFormat = .bgra8Unorm
        layer.framebufferOnly = false
        layer.colorspace = CGColorSpace(name: CGColorSpace.sRGB)
        layer.backgroundColor = CGColor(gray: 0, alpha: 1)
    }

    func show(_ frame: CVPixelBuffer) {
        var created: CVMetalTexture?
        let status = CVMetalTextureCacheCreateTextureFromImage(
            kCFAllocatorDefault, cache, frame, nil, .bgra8Unorm,
            CVPixelBufferGetWidth(frame), CVPixelBufferGetHeight(frame), 0, &created)
        guard status == kCVReturnSuccess, let created else {
            return
        }
        texture = created
        draw()
    }

    func clear() {
        texture = nil
        draw()
    }

    func resize(to size: CGSize, scale: CGFloat) {
        let drawable = CGSize(width: max(1, (size.width * scale).rounded()), height: max(1, (size.height * scale).rounded()))
        layer.contentsScale = scale
        if layer.drawableSize != drawable {
            layer.drawableSize = drawable
            draw()
        }
    }

    private func draw() {
        guard let drawable = layer.nextDrawable(), let commands = queue.makeCommandBuffer() else {
            return
        }
        let target = drawable.texture
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = target
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        pass.colorAttachments[0].storeAction = .store
        commands.makeRenderCommandEncoder(descriptor: pass)?.endEncoding()

        if let texture, let source = CVMetalTextureGetTexture(texture) {
            let scale = min(Double(target.width) / Double(source.width), Double(target.height) / Double(source.height))
            let width = min(target.width, Int((Double(source.width) * scale).rounded()))
            let height = min(target.height, Int((Double(source.height) * scale).rounded()))
            let x = (target.width - width) / 2
            let y = (target.height - height) / 2
            var transform = MPSScaleTransform(scaleX: scale, scaleY: scale, translateX: Double(x), translateY: Double(y))
            scaler.clipRect = MTLRegionMake2D(x, y, width, height)
            withUnsafePointer(to: &transform) { pointer in
                scaler.scaleTransform = pointer
                scaler.encode(commandBuffer: commands, sourceTexture: source, destinationTexture: target)
                scaler.scaleTransform = nil
            }
        }
        let shown = texture
        commands.addCompletedHandler { _ in
            _ = shown
        }
        commands.present(drawable)
        commands.commit()
    }
}
