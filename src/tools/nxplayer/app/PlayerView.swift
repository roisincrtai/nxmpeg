import AppKit
import CoreVideo
import NXPlayerCore

final class PlayerView: NSView {
    private let host = NXPlayerHost.create()
    private var audio: AudioOutput?
    private var timer: Timer?
    private var currentURL: URL?
    private let videoLayer = CALayer()
    private let renderer = MetalRenderer()
    private let caption = NSTextField(wrappingLabelWithString: "")
    private let hint = NSTextField(labelWithString: "Drop a video file here")
    private var captionBuffer = [CChar](repeating: 0, count: 4096)
    private let osd = NSTextField(labelWithString: "")
    private let info = NSTextField(wrappingLabelWithString: "")
    private var osdMessage: String?
    private var osdShowsPosition = false
    private var osdUntil = Date.distantPast
    private var captionsVisible = true
    private var infoVisible = false
    private var infoUpdated = Date.distantPast

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = NSColor.black.cgColor
        videoLayer.contentsGravity = .resizeAspect
        videoLayer.magnificationFilter = .linear
        videoLayer.frame = bounds
        videoLayer.autoresizingMask = [.layerWidthSizable, .layerHeightSizable]
        if let renderer {
            renderer.layer.frame = bounds
            layer?.addSublayer(renderer.layer)
        } else {
            layer?.addSublayer(videoLayer)
        }

        hint.textColor = .secondaryLabelColor
        hint.font = .systemFont(ofSize: 18, weight: .medium)
        hint.alignment = .center
        hint.translatesAutoresizingMaskIntoConstraints = false
        addSubview(hint)

        caption.textColor = .white
        caption.alignment = .center
        caption.font = .systemFont(ofSize: 22, weight: .semibold)
        caption.maximumNumberOfLines = 4
        let shadow = NSShadow()
        shadow.shadowColor = .black
        shadow.shadowBlurRadius = 3
        shadow.shadowOffset = NSSize(width: 1, height: -1)
        caption.shadow = shadow
        caption.translatesAutoresizingMaskIntoConstraints = false
        addSubview(caption)

        for label in [osd, info] {
            label.textColor = .white
            label.drawsBackground = true
            label.backgroundColor = NSColor.black.withAlphaComponent(0.55)
            label.isHidden = true
            label.translatesAutoresizingMaskIntoConstraints = false
            addSubview(label)
        }
        osd.font = .monospacedDigitSystemFont(ofSize: 20, weight: .semibold)
        info.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        info.maximumNumberOfLines = 0

        NSLayoutConstraint.activate([
            hint.centerXAnchor.constraint(equalTo: centerXAnchor),
            hint.centerYAnchor.constraint(equalTo: centerYAnchor),
            caption.centerXAnchor.constraint(equalTo: centerXAnchor),
            caption.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -24),
            caption.widthAnchor.constraint(lessThanOrEqualTo: widthAnchor, multiplier: 0.9),
            osd.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 16),
            osd.topAnchor.constraint(equalTo: topAnchor, constant: 16),
            info.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 16),
            info.topAnchor.constraint(equalTo: osd.bottomAnchor, constant: 8),
            info.widthAnchor.constraint(lessThanOrEqualTo: widthAnchor, multiplier: 0.9, constant: -32),
        ])

        registerForDraggedTypes([.fileURL])
        let timer = Timer(timeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in
            self?.tick()
        }
        RunLoop.main.add(timer, forMode: .common)
        self.timer = timer
        audio = AudioOutput(host: host)
    }

    required init?(coder: NSCoder) {
        nil
    }

    override var acceptsFirstResponder: Bool { true }

    func shutdown() {
        timer?.invalidate()
        audio?.stop()
        host.close()
    }

    func open(_ url: URL) {
        if url.pathExtension.lowercased() == "srt" {
            addSubtitles(url)
            return
        }
        host.close()
        let result = host.open(url.path)
        guard result >= 0 else {
            currentURL = nil
            videoLayer.contents = nil
            renderer?.clear()
            hint.isHidden = false
            report("Cannot play \(url.lastPathComponent)", error: result)
            return
        }
        currentURL = url
        hint.isHidden = true
        infoUpdated = .distantPast
        window?.title = url.lastPathComponent
        let width = Int(host.width())
        let height = Int(host.height())
        if width > 0, height > 0, let window {
            let scale = min(1280.0 / Double(width), 720.0 / Double(height), 2.0)
            let size = NSSize(width: Double(width) * max(1.0, scale), height: Double(height) * max(1.0, scale))
            window.setContentSize(size)
            window.contentAspectRatio = NSSize(width: width, height: height)
        }
    }

    func addSubtitles(_ url: URL) {
        let result = host.add_subtitles(url.path)
        if result < 0 {
            report("Cannot load subtitles \(url.lastPathComponent)", error: result)
        }
    }

    func togglePause() {
        host.set_paused(!host.paused())
    }

    func toggleInfo() {
        infoVisible.toggle()
        info.isHidden = !infoVisible
        infoUpdated = .distantPast
        updateInfo()
    }

    func execute(_ command: String) {
        let parts = command.split(whereSeparator: { $0.isWhitespace }).map(String.init)
        guard let name = parts.first else {
            return
        }
        switch name {
        case "seek":
            guard currentURL != nil, parts.count > 1, let delta = Double(parts[1]) else {
                return
            }
            host.seek(delta)
            flash(nil, position: true)
        case "pause":
            guard currentURL != nil else {
                return
            }
            togglePause()
            flash(host.paused() ? "Paused" : "Playing", position: true)
        case "sub_visibility":
            captionsVisible.toggle()
            caption.isHidden = !captionsVisible
            flash(captionsVisible ? "Captions on" : "Captions off", position: false)
        case "osd_info":
            toggleInfo()
        case "vo_fullscreen":
            window?.toggleFullScreen(nil)
        case "quit":
            NSApp.terminate(nil)
        default:
            flash("Unknown command: \(command)", position: false)
        }
    }

    private func flash(_ message: String?, position: Bool) {
        osdMessage = message
        osdShowsPosition = position
        osdUntil = Date().addingTimeInterval(1.5)
        updateOSD()
    }

    private func updateOSD() {
        guard Date() < osdUntil else {
            osd.isHidden = true
            return
        }
        var parts: [String] = []
        if let osdMessage {
            parts.append(osdMessage)
        }
        if osdShowsPosition {
            parts.append(positionText())
        }
        osd.stringValue = " " + parts.joined(separator: "  ") + " "
        osd.isHidden = false
    }

    private func updateInfo() {
        guard infoVisible, Date().timeIntervalSince(infoUpdated) > 0.25 else {
            return
        }
        infoUpdated = Date()
        var lines: [String] = []
        lines.append(currentURL?.lastPathComponent ?? "nxplayer")
        if currentURL != nil {
            lines.append("Position: " + positionText() + (host.paused() ? "  (paused)" : ""))
        }
        var buffer = [CChar](repeating: 0, count: 8192)
        _ = host.copy_description(&buffer, buffer.count)
        lines.append(String(cString: buffer).trimmingCharacters(in: .whitespacesAndNewlines))
        lines.append(renderer.map { "Rendering: Metal on \($0.deviceName)" } ?? "Rendering: Core Animation")
        lines.append("Captions: " + (captionsVisible ? "on" : "off"))
        info.stringValue = lines.joined(separator: "\n")
    }

    private func positionText() -> String {
        let total = host.duration()
        return total > 0 ? "\(timeText(host.clock())) / \(timeText(total))" : timeText(host.clock())
    }

    private func timeText(_ seconds: Double) -> String {
        let value = max(0, Int(seconds))
        return String(format: "%02d:%02d:%02d", value / 3600, (value / 60) % 60, value % 60)
    }

    private func report(_ title: String, error: Int32) {
        var buffer = [CChar](repeating: 0, count: 256)
        _ = NXPlayerHost.copy_error_string(error, &buffer, buffer.count)
        var formats = [CChar](repeating: 0, count: 4096)
        _ = NXPlayerHost.copy_formats(&formats, formats.count)
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = "\(String(cString: buffer)).\n\nnxmpeg currently reads: \(String(cString: formats))"
        alert.runModal()
    }

    private func tick() {
        updateOSD()
        updateInfo()
        guard currentURL != nil else {
            return
        }
        if let frame = host.copy_video_frame() {
            present(frame)
        }
        let length = captionBuffer.withUnsafeMutableBufferPointer { buffer in
            host.copy_caption(host.clock(), buffer.baseAddress, buffer.count)
        }
        let text = length > 0 ? String(cString: captionBuffer) : ""
        if caption.stringValue != text {
            caption.stringValue = text
        }
    }

    override func layout() {
        super.layout()
        resizeRenderer()
    }

    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        resizeRenderer()
    }

    private func resizeRenderer() {
        guard let renderer else {
            return
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        renderer.layer.frame = bounds
        CATransaction.commit()
        renderer.resize(to: bounds.size, scale: window?.backingScaleFactor ?? 2)
    }

    private func present(_ frame: CVPixelBuffer) {
        if let renderer {
            renderer.show(frame)
            return
        }
        guard let surface = CVPixelBufferGetIOSurface(frame)?.takeUnretainedValue() else {
            return
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        videoLayer.contents = surface
        CATransaction.commit()
    }

    override func mouseDown(with event: NSEvent) {
        if event.clickCount == 2, let command = binding(for: "MOUSE_BTN0_DBL") {
            execute(command)
        } else {
            super.mouseDown(with: event)
        }
    }

    override func keyDown(with event: NSEvent) {
        let modifiers = event.modifierFlags.intersection([.command, .control, .option])
        guard modifiers.isEmpty, let key = keyName(event), let command = binding(for: key) else {
            super.keyDown(with: event)
            return
        }
        execute(command)
    }

    private func binding(for key: String) -> String? {
        var buffer = [CChar](repeating: 0, count: 256)
        let length = NXPlayerHost.copy_binding(key, &buffer, buffer.count)
        return length > 0 ? String(cString: buffer) : nil
    }

    private func keyName(_ event: NSEvent) -> String? {
        let names: [UInt16: String] = [
            123: "LEFT", 124: "RIGHT", 125: "DOWN", 126: "UP", 49: "SPACE", 36: "ENTER", 76: "ENTER",
            53: "ESC", 48: "TAB", 51: "BS", 117: "DEL", 116: "PGUP", 121: "PGDWN", 115: "HOME", 119: "END",
        ]
        if let name = names[event.keyCode] {
            return name
        }
        guard let characters = event.charactersIgnoringModifiers, characters.count == 1 else {
            return nil
        }
        return characters
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        fileURL(from: sender) != nil ? .copy : []
    }

    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        guard let url = fileURL(from: sender) else {
            return false
        }
        open(url)
        return true
    }

    private func fileURL(from sender: NSDraggingInfo) -> URL? {
        let options: [NSPasteboard.ReadingOptionKey: Any] = [.urlReadingFileURLsOnly: true]
        return (sender.draggingPasteboard.readObjects(forClasses: [NSURL.self], options: options) as? [URL])?.first
    }
}
