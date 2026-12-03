import AppKit
import SwiftUI

@MainActor
final class StudioDelegate: NSObject, NSApplicationDelegate {
    let model = StudioModel()
    private var keyboard: Any?
    private var padTimer: Timer?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        keyboard = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp]) { [weak self] event in
            let handled = MainActor.assumeIsolated {
                self?.model.handleKey(event) == true
            }
            return handled ? nil : event
        }
        let timer = Timer(timeInterval: 1.0 / 60, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.model.pollGamepad() }
        }
        RunLoop.main.add(timer, forMode: .common)
        padTimer = timer
    }

    func applicationDidResignActive(_ notification: Notification) { model.resetKeys() }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard model.active else { return .terminateNow }
        model.stop { sender.reply(toApplicationShouldTerminate: true) }
        return .terminateLater
    }

    func applicationWillTerminate(_ notification: Notification) {
        if let keyboard { NSEvent.removeMonitor(keyboard) }
        padTimer?.invalidate()
    }
}

@main
@MainActor
struct TASStudioApp: App {
    @NSApplicationDelegateAdaptor(StudioDelegate.self) private var delegate

    var body: some Scene {
        Window("MHGU TAS Studio", id: "studio") {
            StudioView(model: delegate.model)
                .frame(minWidth: 900, minHeight: 650)
                .task { delegate.model.openInitialPath() }
        }
        .defaultSize(width: 1190, height: 840)
    }
}
