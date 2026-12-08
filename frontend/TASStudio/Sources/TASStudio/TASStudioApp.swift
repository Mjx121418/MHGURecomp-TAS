import AppKit
import SwiftUI

@MainActor
final class StudioDelegate: NSObject, NSApplicationDelegate {
    let model = StudioModel()
    private var inputMonitor: Any?
    private var padTimer: Timer?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        let inputEvents: NSEvent.EventTypeMask = [.keyDown, .keyUp, .leftMouseDown, .rightMouseDown, .otherMouseDown]
        inputMonitor = NSEvent.addLocalMonitorForEvents(matching: inputEvents) { [weak self] event in
            let handled = MainActor.assumeIsolated {
                switch event.type {
                case .keyDown, .keyUp:
                    return self?.model.handleKey(event) == true
                default:
                    self?.model.handleMouseDown(event)
                    return false
                }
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
        if let inputMonitor { NSEvent.removeMonitor(inputMonitor) }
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
