import AVFoundation
import NXPlayerCore

final class AudioOutput {
    private let engine = AVAudioEngine()
    private var source: AVAudioSourceNode?

    init(host: NXPlayerHost) {
        let rate = Double(NXPlayerHost.audio_rate())
        let channels = Int(NXPlayerHost.audio_channels())
        guard let format = AVAudioFormat(standardFormatWithSampleRate: rate, channels: AVAudioChannelCount(channels)) else {
            return
        }
        var scratch = [Float](repeating: 0, count: 16384 * channels)
        let node = AVAudioSourceNode(format: format) { _, _, frameCount, bufferList in
            let frames = Int(frameCount)
            if scratch.count < frames * channels {
                scratch = [Float](repeating: 0, count: frames * channels)
            }
            scratch.withUnsafeMutableBufferPointer { buffer in
                _ = host.render_audio(buffer.baseAddress, Int32(frames))
            }
            let buffers = UnsafeMutableAudioBufferListPointer(bufferList)
            for (channel, audioBuffer) in buffers.enumerated() {
                guard let data = audioBuffer.mData?.assumingMemoryBound(to: Float.self) else {
                    continue
                }
                let c = min(channel, channels - 1)
                for i in 0..<frames {
                    data[i] = scratch[i * channels + c]
                }
            }
            return noErr
        }
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        source = node
        try? engine.start()
    }

    func stop() {
        engine.stop()
        if let source {
            engine.detach(source)
        }
        source = nil
    }
}
