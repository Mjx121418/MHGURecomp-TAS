import AppKit
import GameController
import SwiftUI
import TASRuntime
import TASWire

enum PadButton: Int, CaseIterable, Identifiable {
    case a, b, x, y, lStick, rStick, l, r, zl, zr, plus, minus, left, up, right, down

    var id: Int { rawValue }
    var bit: UInt16 { 1 << rawValue }
    var label: String {
        ["A", "B", "X", "Y", "L Stick", "R Stick", "L", "R", "ZL", "ZR", "+", "−",
         "←", "↑", "→", "↓"][rawValue]
    }
}

@MainActor
final class StudioModel: ObservableObject {
    static let stickLimit = Int(Int16.max)

    @Published private(set) var session: SessionState?
    @Published private(set) var previousInspection: CheckpointState?
    @Published private(set) var preview: CGImage?
    @Published private(set) var previewNumber: UInt64 = 0
    @Published private(set) var active = false
    @Published private(set) var exportingVideo = false
    @Published private(set) var transferringState = false
    @Published private(set) var stateLoadCount: UInt64 = 0
    @Published private(set) var input = ControllerInput()
    @Published private(set) var latchedButtons: UInt16 = 0
    @Published private(set) var stickValues = [0, 0, 0, 0]
    @Published private(set) var physicalStickValues = [0, 0, 0, 0]
    @Published var message: String?
    @Published var hasError = false
    @Published var frameCount: UInt32 = 1

    private let driver = LocalSession()
    private var keys = Set<UInt16>()
    private var lastSent = ControllerInput()
    private var pad = ControllerInput()
    private var openedInitial = false
    private var nativeLaunch: (executable: URL, environment: [String: String])?
    private var restartingNative = false
    private var awaitingNativeState: NativeStateSlot?

    var canUseSavestates: Bool { session?.canUseSavestates == true && !transferringState }
    var frameCountLimit: UInt32 {
        guard let session, session.limit != 0 else { return .max }
        return max(1, UInt32(clamping: session.limit - min(session.checkpoint, session.limit)))
    }
    var selectedFrameCount: UInt32 { min(frameCount, frameCountLimit) }

    var canUseSoftwareKeyboard: Bool {
        guard !transferringState, let session, session.live, !session.pending,
              session.inspection?.keyboard != nil else { return false }
        return session.mode == .paused || session.mode == .running
    }

    var displayedButtons: UInt16 {
        if let session, !session.live { return session.inspection?.appliedInput?.buttons ?? 0 }
        return latchedButtons
    }

    var displayedStickValues: [Int] {
        guard let session, !session.live else { return stickValues }
        guard let sticks = session.inspection?.appliedInput?.sticks, sticks.count == 4 else { return [0, 0, 0, 0] }
        return sticks.map(Int.init)
    }

    func openInitialPath() {
        guard !openedInitial else { return }
        openedInitial = true
        if let path = CommandLine.arguments.dropFirst().first(where: { !$0.hasPrefix("-") }) {
            launch(URL(fileURLWithPath: path))
        }
    }

    func launch(_ executable: URL, environment: [String: String] = ProcessInfo.processInfo.environment,
                isolateSave: Bool = false, startReplay: Bool = false, video: VideoOutput? = nil,
                nativeState: NativeStateSlot? = nil) {
        guard !active else { return }
        guard FileManager.default.isExecutableFile(atPath: executable.path) else {
            message = "Choose an executable MHGURecomp build."
            hasError = true
            return
        }
        session = nil
        previousInspection = nil
        preview = nil
        previewNumber = 0
        active = true
        exportingVideo = video != nil
        nativeLaunch = environment["MHGU_TAS_NATIVE_STATE"] == "1" ? (executable, environment) : nil
        awaitingNativeState = nativeState
        transferringState = nativeState != nil
        hasError = false
        message = nativeState != nil ? "Loading state…" : exportingVideo ? "Exporting video…" : "Starting the game…"
        keys.removeAll()
        latchedButtons = 0
        stickValues = [0, 0, 0, 0]
        physicalStickValues = [0, 0, 0, 0]
        pad = ControllerInput()
        input = ControllerInput()
        lastSent = input
        driver.start(executable: executable, environment: environment, isolateSave: isolateSave || nativeLaunch != nil,
                     startReplay: startReplay, video: video, nativeState: nativeState) { [weak self] event in self?.receive(event) }
    }

    private func receive(_ event: LocalSession.Event) {
        switch event {
        case let .state(state):
            if let restored = awaitingNativeState, state.mode == .paused {
                awaitingNativeState = nil
                transferringState = false
                adoptInput(from: state)
                message = "Loaded \(restored.directory.lastPathComponent)."
            }
            if session == nil && state.canUseSavestates { adoptInput(from: state) }
            if let current = session?.inspection, let next = state.inspection, current.index != next.index {
                previousInspection = current.index < next.index ? current : nil
            }
            session = state
            if message == "Starting the game…" { message = nil }
        case let .frame(frame):
            guard let provider = CGDataProvider(data: frame.pixels as CFData) else { return }
            let info = CGBitmapInfo(rawValue: frame.bgra
                ? CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.noneSkipFirst.rawValue
                : CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue)
            preview = CGImage(width: frame.width, height: frame.height, bitsPerComponent: 8, bitsPerPixel: 32,
                              bytesPerRow: frame.width * 4, space: (CGColorSpace(name: CGColorSpace.sRGB) ?? CGColorSpaceCreateDeviceRGB()),
                              bitmapInfo: info, provider: provider, decode: nil,
                              shouldInterpolate: true, intent: .defaultIntent)
            previewNumber = frame.number
        case let .error(text):
            message = text
            hasError = true
        case let .video(url):
            message = "Exported \(url.lastPathComponent)."
        case let .exit(status):
            let wasExporting = exportingVideo
            exportingVideo = false
            active = false
            transferringState = false
            session = nil
            previousInspection = nil
            resetKeys()
            if restartingNative { return }
            let wasLoading = awaitingNativeState != nil
            awaitingNativeState = nil
            if let status, status != 0 {
                message = wasLoading ? "Could not load this native state. Check the build, game data and renderer. See terminal output." :
                    "Game exited with status \(status). See the game’s terminal output."
                hasError = true
            } else if !hasError {
                if !wasExporting { message = "Session ended." }
                else if message == "Exporting video…" { message = "Video export cancelled." }
            }
        }
    }

    func playPause() {
        guard !transferringState, let session, !session.pending else { return }
        if session.canAdvance {
            updateInput()
            driver.send { try $0.resume() }
        } else if session.mode == .running || session.mode == .stepping {
            driver.send { try $0.pause() }
        }
    }

    func step(_ count: UInt32) {
        guard !transferringState, let session, session.canAdvance, count > 0 else { return }
        if session.limit > 0, UInt64(count) > session.limit - session.checkpoint {
            message = "Only \(session.limit - session.checkpoint) intervals remain."
            hasError = true
            return
        }
        updateInput()
        driver.send { try $0.step(count) }
    }

    func setSoftwareKeyboard(_ action: SoftwareKeyboardAction?, text: String, prompt: UInt32) {
        guard canUseSoftwareKeyboard, session?.inspection?.keyboard?.id == prompt else { return }
        driver.send { try $0.setKeyboard(prompt: prompt, action: action, text: text) }
    }

    func stop(completion: (() -> Void)? = nil) {
        restartingNative = false
        driver.stop(completion: completion)
    }

    func recordFromHere() {
        guard !transferringState, session?.canRecordFromHere == true else { return }
        transferringState = true
        driver.send { [weak self] connection in
            defer { DispatchQueue.main.async { self?.transferringState = false } }
            let state = try connection.recordFromHere()
            DispatchQueue.main.async {
                guard let self else { return }
                self.session = state
                self.adoptInput(from: state)
                self.message = "Recording from checkpoint \(state.checkpoint)."
                self.hasError = false
            }
        }
    }

    func saveState() {
        guard canUseSavestates else { return }
        let panel = NSSavePanel()
        panel.title = "Save TAS State"
        panel.nameFieldStringValue = "Checkpoint \(session?.checkpoint ?? 0).mhgu-state"
        panel.prompt = "Save State"
        if panel.runModal() == .OK, let url = panel.url { transferState(at: url, loading: false) }
    }

    func loadState() {
        guard canUseSavestates else { return }
        let panel = NSOpenPanel()
        panel.title = "Load TAS State"
        panel.prompt = "Load State"
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        if panel.runModal() == .OK, let url = panel.url {
            if let launch = nativeLaunch {
                do {
                    let slot = try NativeStateSlot(opening: url)
                    restartingNative = true
                    transferringState = true
                    hasError = false
                    message = "Loading state…"
                    driver.stop { [weak self] in
                        guard let self, self.restartingNative else { return }
                        self.restartingNative = false
                        self.launch(launch.executable, environment: launch.environment, nativeState: slot)
                    }
                } catch {
                    hasError = true
                    message = error.localizedDescription
                }
            } else { transferState(at: url, loading: true) }
        }
    }

    private func transferState(at url: URL, loading: Bool) {
        guard canUseSavestates else { return }
        transferringState = true
        hasError = false
        message = loading ? "Loading state…" : "Saving state…"
        driver.transferState(at: url, loading: loading) { [weak self] result in
            guard let self else { return }
            self.transferringState = false
            guard case let .success(restored) = result else { return }
            if let restored {
                self.stateLoadCount &+= 1
                self.previousInspection = nil
                self.session = restored
                self.preview = nil
                self.previewNumber = 0
                self.adoptInput(from: restored)
            }
            self.message = loading ? "Loaded \(url.lastPathComponent)." : "Saved \(url.lastPathComponent)."
        }
    }

    private func adoptInput(from state: SessionState) {
        guard state.sticks.count == 4 else { return }
        keys.removeAll()
        pad = ControllerInput()
        physicalStickValues = [0, 0, 0, 0]
        latchedButtons = state.buttons
        stickValues = state.sticks.map(Int.init)
        input = ControllerInput(buttons: state.buttons, sticks: state.sticks)
        lastSent = input
    }

    func exportMovie() {
        guard session?.canExport == true, session?.mode == .paused, session?.pending == false else { return }
        let panel = NSSavePanel()
        panel.title = "Export TAS Input Movie"
        panel.nameFieldStringValue = "input-script.bin"
        panel.prompt = "Export"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        exportMovie(to: url)
    }

    func exportMovie(to url: URL) {
        guard session?.canExport == true, session?.mode == .paused, session?.pending == false else { return }
        driver.exportMovie(to: url) { [weak self] embedded in
            self?.message = embedded ? "Exported \(url.lastPathComponent)." :
                "Exported legacy inputs to \(url.lastPathComponent). Supply the original save and time for replay."
            self?.hasError = false
        }
    }

    func setButton(_ button: PadButton, pressed: Bool) {
        let next = pressed ? latchedButtons | button.bit : latchedButtons & ~button.bit
        guard next != latchedButtons else { return }
        latchedButtons = next
        updateInput()
    }

    func setStickAxis(_ axis: Int, value: Int) {
        stickValues[axis] = Self.clampStickAxis(value)
        updateInput()
    }

    func setStick(startingAt firstAxis: Int, x: Int, y: Int) {
        stickValues.replaceSubrange(firstAxis..<(firstAxis + 2), with: [Self.clampStickAxis(x), Self.clampStickAxis(y)])
        updateInput()
    }

    func clearInput() {
        keys.removeAll()
        latchedButtons = 0
        stickValues = [0, 0, 0, 0]
        updateInput()
    }

    func resetKeys() {
        keys.removeAll()
        pad = ControllerInput()
        updateInput()
    }

    func handleMouseDown(_ event: NSEvent) {
        guard NSApp.modalWindow == nil, let window = event.window, window.sheetParent == nil,
              let editor = window.firstResponder as? NSTextView, editor.isFieldEditor else { return }

        // AppKit may place the shared field editor inside a clip view within the text box.
        let control: NSView? = editor.delegate as? NSControl
        let field = control ?? sequence(first: editor as NSView, next: { $0.superview })
            .first(where: { $0 is NSControl }) ?? editor
        let location = field.convert(event.locationInWindow, from: nil)
        guard !field.visibleRect.contains(location) else { return }

        // Let AppKit transfer the field editor directly when the user clicks another editable field.
        if event.type == .leftMouseDown, let content = window.contentView {
            let root = content.superview ?? content
            let point = root.superview?.convert(event.locationInWindow, from: nil) ?? event.locationInWindow
            if let hit = root.hitTest(point),
               sequence(first: hit, next: { $0.superview }).contains(where: {
                   guard let target = $0 as? NSTextField else { return false }
                   return target.isEnabled && target.isEditable
               }) { return }
        }
        endFieldEditing(in: window)
    }

    private func endFieldEditing(in window: NSWindow) {
        if !window.makeFirstResponder(nil) { window.endEditing(for: nil) }
    }

    func handleKey(_ event: NSEvent) -> Bool {
        let code = event.keyCode
        let down = event.type == .keyDown
        if !down, keys.remove(code) != nil {
            updateInput()
            return true
        }
        guard NSApp.modalWindow == nil,
              event.modifierFlags.intersection([.command, .control, .option]).isEmpty else { return false }
        if let window = event.window, let editor = window.firstResponder as? NSTextView {
            // Let the input method handle Escape while composing text.
            guard down, code == 53, !event.isARepeat, editor.isFieldEditor, !editor.hasMarkedText() else { return false }
            endFieldEditing(in: window)
            return true
        }
        guard active else { return false }
        if code == 35 || code == 45 { // P / N
            if down && !event.isARepeat {
                if code == 35 { playPause() } else { step(1) }
            }
            return true
        }
        guard session?.live == true, Self.keyButtons[code] != nil || [0, 1, 2, 13, 56].contains(code) else {
            return false
        }
        if down, keys.insert(code).inserted { updateInput() }
        return true
    }

    func pollGamepad() {
        var current = ControllerInput()
        if active, NSApp.isActive, NSApp.modalWindow == nil,
           let gamepad = GCController.controllers().first?.extendedGamepad {
            let buttons: [(PadButton, GCControllerButtonInput?)] = [
                (.a, gamepad.buttonB), (.b, gamepad.buttonA), (.x, gamepad.buttonY), (.y, gamepad.buttonX),
                (.l, gamepad.leftShoulder), (.r, gamepad.rightShoulder),
                (.zl, gamepad.leftTrigger), (.zr, gamepad.rightTrigger),
                (.plus, gamepad.buttonMenu), (.minus, gamepad.buttonOptions),
                (.lStick, gamepad.leftThumbstickButton), (.rStick, gamepad.rightThumbstickButton),
                (.left, gamepad.dpad.left), (.right, gamepad.dpad.right),
                (.up, gamepad.dpad.up), (.down, gamepad.dpad.down)
            ]
            for (button, value) in buttons where value?.isPressed == true { current.buttons |= button.bit }
            current.sticks = [gamepad.leftThumbstick.xAxis, gamepad.leftThumbstick.yAxis,
                              gamepad.rightThumbstick.xAxis, gamepad.rightThumbstick.yAxis].map {
                abs($0.value) < 0.09 ? 0 : Self.axis(Double($0.value))
            }
        }
        if current != pad {
            pad = current
            updateInput()
        }
    }

    private func updateInput() {
        var buttons = latchedButtons | pad.buttons
        for key in keys { buttons |= Self.keyButtons[key]?.bit ?? 0 }
        let dx = (keys.contains(2) ? 1.0 : 0) - (keys.contains(0) ? 1.0 : 0)
        let dy = (keys.contains(13) ? 1.0 : 0) - (keys.contains(1) ? 1.0 : 0)
        let strength = (keys.contains(56) ? 0.5 : 1.0) * (dx != 0 && dy != 0 ? 0.707106 : 1)
        let keyboard = [dx * strength, dy * strength, 0, 0]
        let limit = Double(Self.stickLimit)
        let gamepad = pad.sticks.map { Double($0) / limit }
        let physical = (0..<4).map { Int(Self.axis(gamepad[$0] + keyboard[$0])) }
        if physicalStickValues != physical { physicalStickValues = physical }
        let sticks = (0..<4).map { i in
            Self.axis(Double(stickValues[i]) / limit + gamepad[i] + keyboard[i])
        }
        let packet = ControllerInput(buttons: buttons, sticks: sticks)
        if input != packet { input = packet }
        guard !transferringState, session?.live == true, packet != lastSent else { return }
        lastSent = packet
        driver.send { try $0.setInput(packet) }
    }

    private static func axis(_ value: Double) -> Int16 {
        Int16((max(-1, min(1, value)) * Double(stickLimit)).rounded())
    }

    private static func clampStickAxis(_ value: Int) -> Int {
        max(-stickLimit, min(stickLimit, value))
    }

    private static let keyButtons: [UInt16: PadButton] = [
        38: .a, 40: .b, 32: .x, 34: .y, 49: .b, // J K U I Space
        12: .l, 14: .r, 17: .zl, 16: .zr, // Q E T Y
        36: .plus, 51: .minus, 123: .left, 124: .right, 125: .down, 126: .up
    ]
}
