import AppKit
import NXPlayerCore
import UniformTypeIdentifiers

final class AppDelegate: NSObject, NSApplicationDelegate {
    private var window: NSWindow?
    private var playerView: PlayerView?
    private var pending: [URL] = []

    func applicationDidFinishLaunching(_ notification: Notification) {
        if let plugins = Bundle.main.builtInPlugInsURL?.appendingPathComponent("nxmpeg", isDirectory: true) {
            _ = NXPlayerHost.load_plugins(plugins.path)
        }
        loadConfig()
        installMenu()
        let view = PlayerView(frame: NSRect(x: 0, y: 0, width: 800, height: 450))
        let window = NSWindow(
            contentRect: view.frame,
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false)
        window.title = "nxplayer"
        window.contentView = view
        window.minSize = NSSize(width: 320, height: 200)
        window.collectionBehavior = [.fullScreenPrimary]
        window.center()
        window.makeKeyAndOrderFront(nil)
        window.makeFirstResponder(view)
        self.window = window
        playerView = view
        NSApp.activate(ignoringOtherApps: true)

        let arguments = CommandLine.arguments.dropFirst().filter { !$0.hasPrefix("-") }
        pending.append(contentsOf: arguments.map { URL(fileURLWithPath: $0) })
        for url in pending {
            view.open(url)
        }
        pending.removeAll()
    }

    func application(_ application: NSApplication, open urls: [URL]) {
        guard let view = playerView else {
            pending.append(contentsOf: urls)
            return
        }
        for url in urls {
            view.open(url)
        }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    func applicationWillTerminate(_ notification: Notification) {
        playerView?.shutdown()
    }

    private func installMenu() {
        let menu = NSMenu()
        let appItem = NSMenuItem()
        menu.addItem(appItem)
        let appMenu = NSMenu()
        appMenu.addItem(withTitle: "Quit nxplayer", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appItem.submenu = appMenu

        let fileItem = NSMenuItem()
        menu.addItem(fileItem)
        let fileMenu = NSMenu(title: "File")
        fileMenu.addItem(withTitle: "Open…", action: #selector(openDocument(_:)), keyEquivalent: "o")
        fileMenu.addItem(withTitle: "Add Subtitles…", action: #selector(openSubtitles(_:)), keyEquivalent: "s")
        fileItem.submenu = fileMenu

        let playbackItem = NSMenuItem()
        menu.addItem(playbackItem)
        let playbackMenu = NSMenu(title: "Playback")
        playbackMenu.addItem(withTitle: "Play/Pause", action: #selector(togglePause(_:)), keyEquivalent: " ")
        playbackMenu.addItem(withTitle: "Stream Information", action: #selector(showInfo(_:)), keyEquivalent: "i")
        playbackItem.submenu = playbackMenu
        NSApp.mainMenu = menu
    }

    @objc private func openDocument(_ sender: Any?) {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url {
            playerView?.open(url)
        }
    }

    @objc private func openSubtitles(_ sender: Any?) {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        if panel.runModal() == .OK, let url = panel.url {
            playerView?.addSubtitles(url)
        }
    }

    @objc private func togglePause(_ sender: Any?) {
        playerView?.togglePause()
    }

    @objc private func showInfo(_ sender: Any?) {
        playerView?.toggleInfo()
    }

    private func loadConfig() {
        guard let url = Bundle.main.resourceURL?.appendingPathComponent("share/etc/config_nxmpeg.yaml") else {
            return
        }
        if NXPlayerHost.load_config(url.path) < 0 {
            var buffer = [CChar](repeating: 0, count: 1024)
            _ = NXPlayerHost.copy_config_error(&buffer, buffer.count)
            let alert = NSAlert()
            alert.messageText = "nxplayer configuration"
            alert.informativeText = String(cString: buffer)
            alert.runModal()
        }
    }
}
