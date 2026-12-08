import AppKit
import SwiftUI
import TASWire
import XCTest
@testable import TASStudio

final class StudioAcceptanceTests: XCTestCase {
    @MainActor
    func testWindowWithNativeRuntime() async throws {
        var environment = ProcessInfo.processInfo.environment
        guard let executable = environment["MHGU_STUDIO_TEST_GAME"],
              let startingSave = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set MHGU_STUDIO_TEST_GAME and MHGU_STUDIO_TEST_SAVE on a logged-in Mac.")
        }
        let work = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: work) }
        let save = work.appendingPathComponent("save")
        try FileManager.default.copyItem(at: URL(fileURLWithPath: startingSave), to: save)
        environment["MHGU_SAVE_DIR"] = save.path
        environment["MHGU_TAS_BOOT_CHECKPOINTS"] = "200"
        environment.removeValue(forKey: "MHGU_TAS_INPUT_SCRIPT")
        environment.removeValue(forKey: "MHGU_TAS_RECORD_INPUT")
        environment.removeValue(forKey: "MHGU_TAS_REPLAY_TRACE")

        let application = NSApplication.shared
        application.setActivationPolicy(.regular)
        let model = StudioModel()
        let content = NSHostingView(rootView: StudioView(model: model))
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1190, height: 840),
                              styleMask: [.titled, .closable, .resizable], backing: .buffered, defer: false)
        window.contentView = content
        window.orderFront(nil)
        model.launch(URL(fileURLWithPath: executable), environment: environment, isolateSave: true)
        defer {
            model.stop()
            window.orderOut(nil)
        }

        func waitFor(_ description: String, _ condition: () -> Bool) async throws {
            let deadline = DispatchTime.now() + .seconds(120)
            while !condition() {
                if model.hasError {
                    throw NSError(domain: "StudioAcceptanceTests", code: 1,
                                  userInfo: [NSLocalizedDescriptionKey: model.message ?? description])
                }
                if DispatchTime.now() >= deadline {
                    throw NSError(domain: "StudioAcceptanceTests", code: 2,
                                  userInfo: [NSLocalizedDescriptionKey: "Timed out waiting for \(description)."])
                }
                try await Task.sleep(nanoseconds: 25_000_000)
            }
        }

        try await waitFor("the first paused checkpoint") { model.session?.canAdvance == true }
        XCTAssertEqual(model.session?.checkpoint, 1)
        model.setButton(.a, pressed: true)
        model.setButton(.a, pressed: true)
        model.setButton(.b, pressed: true)
        model.setButton(.b, pressed: false)
        XCTAssertEqual(model.input.buttons, 1)
        model.setStick(startingAt: 0, x: -16_384, y: 16_383)
        model.setStickAxis(2, value: 32_768)
        model.setStickAxis(3, value: -32_768)
        XCTAssertEqual(model.input.sticks, [-16_384, 16_383, 32_767, -32_767])
        model.step(3)
        try await waitFor("the counted step") {
            model.session?.checkpoint == 4 && model.session?.mode == .paused
        }
        XCTAssertEqual(model.session?.inspection?.index, 4)
        XCTAssertEqual(model.session?.buttons, 1)
        let movie = work.appendingPathComponent("recording.bin")
        model.exportMovie(to: movie)
        try await waitFor("the exported movie") { FileManager.default.fileExists(atPath: movie.path) }
        let replay = try InputMovie.prepareReplay(at: movie, in: work)
        XCTAssertNotNil(replay.start)
        let data = try Data(contentsOf: replay.input)
        XCTAssertEqual(data.prefix(8), Data("MHGUTAS1".utf8))
        XCTAssertEqual(data.count, 16 + 3 * 24)
        XCTAssertEqual(Array(data[16..<24]), [1, 0, 0, 0, 0, 0, 0, 0])
        XCTAssertEqual(Array(data[24..<40]), [0, 192, 255, 255, 255, 63, 0, 0, 255, 127, 0, 0, 1, 128, 255, 255])

        model.setButton(.a, pressed: false)
        try await waitFor("release of A") { model.session?.buttons == 0 }
        model.clearInput()
        model.playPause()
        try await waitFor("continuous play") { model.session?.mode == .running && (model.session?.checkpoint ?? 0) >= 6 }
        try await waitFor("a rendered game preview") { model.preview != nil }
        model.playPause()
        try await waitFor("pause after resuming") { model.session?.mode == .paused }
        let image = try XCTUnwrap(model.preview)
        XCTAssertGreaterThan(image.width, 150)
        XCTAssertGreaterThan(image.height, 100)
        content.layoutSubtreeIfNeeded()
        window.displayIfNeeded()
        XCTAssertTrue(window.isVisible)
        model.stop()
        try await waitFor("clean shutdown") { !model.active }
        XCTAssertFalse(model.hasError)

        var replayInput = data
        let secondPacket = 16 + 24
        let secondSticks: [Int32] = [8_192, -4_096, 0, 16_384]
        replayInput[secondPacket] = UInt8(PadButton.b.bit)
        replayInput.replaceSubrange((secondPacket + 8)..<(secondPacket + 24),
                                    with: secondSticks.map(\.littleEndian).withUnsafeBytes { Data($0) })
        let replayMovie = work.appendingPathComponent("replay.bin")
        try InputMovie.wrap(replayInput, start: XCTUnwrap(replay.start)).write(to: replayMovie)
        environment["MHGU_TAS_INPUT_SCRIPT"] = replayMovie.path
        environment["MHGU_TAS_BOOT_CHECKPOINTS"] = "4"
        model.launch(URL(fileURLWithPath: executable), environment: environment, isolateSave: true)
        try await waitFor("the start of replay") { model.session?.canAdvance == true }
        XCTAssertEqual(model.displayedButtons, 0)
        XCTAssertEqual(model.displayedStickValues, [0, 0, 0, 0])

        model.step(1)
        try await waitFor("the replayed A press") {
            model.session?.mode == .paused && model.session?.checkpoint == 2
        }
        XCTAssertEqual(model.displayedButtons, PadButton.a.bit)
        XCTAssertEqual(model.displayedStickValues, [-16_384, 16_383, 32_767, -32_767])
        XCTAssertEqual(model.latchedButtons, 0)
        model.step(1)
        try await waitFor("the replayed B press") {
            model.session?.mode == .paused && model.session?.checkpoint == 3
        }
        XCTAssertEqual(model.displayedButtons, PadButton.b.bit)
        XCTAssertEqual(model.displayedStickValues, secondSticks.map(Int.init))

        model.recordFromHere()
        try await waitFor("live control after replay") { model.session?.live == true && !model.transferringState }
        XCTAssertEqual(model.displayedButtons, 0)
        XCTAssertEqual(model.displayedStickValues, [0, 0, 0, 0])
        model.setButton(.x, pressed: true)
        model.setStickAxis(0, value: 4_096)
        XCTAssertEqual(model.displayedButtons, PadButton.x.bit)
        XCTAssertEqual(model.displayedStickValues, [4_096, 0, 0, 0])
        try await waitFor("the new live input") {
            model.session?.buttons == PadButton.x.bit && model.session?.sticks == [4_096, 0, 0, 0]
        }
        model.stop()
        try await waitFor("the branched session to exit") { !model.active }
    }
}
