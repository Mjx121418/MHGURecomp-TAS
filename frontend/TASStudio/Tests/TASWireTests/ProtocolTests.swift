import Foundation
import TASRuntime
import XCTest
@testable import TASWire

final class ProtocolTests: XCTestCase {
    func testInputPacket() throws {
        let input = ControllerInput(buttons: 0x8040, sticks: [-32767, -1, 0, 32767])
        XCTAssertEqual(Array(try input.encode()), [128, 64, 128, 1, 255, 255, 0, 0, 127, 255])
        XCTAssertThrowsError(try ControllerInput(sticks: [0]).encode())
        XCTAssertThrowsError(try ControllerInput(sticks: [.min, 0, 0, 0]).encode())
    }

    func testFramePacket() throws {
        var data = Data()
        data.appendBigEndian(UInt64(123))
        data.appendBigEndian(UInt32(1))
        data.appendBigEndian(UInt32(2))
        data.append(contentsOf: [1, 1, 2, 3, 255, 4, 5, 6, 255])
        let frame = try PreviewFrame(payload: data)
        XCTAssertEqual(frame.number, 123)
        XCTAssertEqual(frame.width, 1)
        XCTAssertEqual(frame.height, 2)
        XCTAssertTrue(frame.bgra)
        XCTAssertEqual(Array(frame.pixels), [1, 2, 3, 255, 4, 5, 6, 255])
        data.removeLast()
        XCTAssertThrowsError(try PreviewFrame(payload: data))
    }

    func testCheckpointState() throws {
        let data = Data("""
            {"mode":"paused","checkpoint":3,"limit":4,"pending":false,"live":true,
             "canExport":true,"buttons":1,"sticks":[-50,0,0,50],
             "inspection":{"index":3,"tick":1280000,"quest_number":425,
                           "players":null,"enemies":[null,{"readable":true,"hp_bits":1350}]}}
            """.utf8)
        let state = try JSONDecoder().decode(SessionState.self, from: data)
        XCTAssertTrue(state.canAdvance)
        XCTAssertEqual(state.inspection?.questNumber, 425)
        XCTAssertEqual(state.inspection?.enemies?[1]?.hpBits, 1350)
    }

    @MainActor
    func testFrontendSessionWithNativeRuntime() async throws {
        var environment = ProcessInfo.processInfo.environment
        guard let executable = environment["MHGU_STUDIO_TEST_GAME"],
              let startingSave = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set MHGU_STUDIO_TEST_GAME and MHGU_STUDIO_TEST_SAVE to exercise the frontend launcher.")
        }
        let save = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.copyItem(at: URL(fileURLWithPath: startingSave), to: save)
        defer { try? FileManager.default.removeItem(at: save) }
        environment["MHGU_SAVE_DIR"] = save.path
        environment["MHGU_TAS_BOOT_CHECKPOINTS"] = "200"
        environment.removeValue(forKey: "MHGU_TAS_INPUT_SCRIPT")
        environment.removeValue(forKey: "MHGU_TAS_RECORD_INPUT")
        environment.removeValue(forKey: "MHGU_TAS_REPLAY_TRACE")

        let driver = LocalSession()
        defer { driver.stop() }
        var state: SessionState?
        var preview: PreviewFrame?
        var errorMessage: String?
        var exitStatus: Int32?
        driver.start(executable: URL(fileURLWithPath: executable), environment: environment) { event in
            switch event {
            case let .state(next): state = next
            case let .frame(next): preview = next
            case let .error(message): errorMessage = message
            case let .exit(status): exitStatus = status
            }
        }

        func waitFor(_ description: String, _ condition: () -> Bool) async throws {
            let deadline = DispatchTime.now() + .seconds(60)
            while !condition() {
                if let errorMessage { throw ProtocolError.invalidMessage(errorMessage) }
                if DispatchTime.now() >= deadline {
                    throw ProtocolError.invalidMessage("Timed out waiting for \(description).")
                }
                try await Task.sleep(nanoseconds: 25_000_000)
            }
        }

        try await waitFor("the frontend's first paused checkpoint") { state?.canAdvance == true }
        XCTAssertEqual(state?.checkpoint, 1)
        driver.send { client in
            try client.setInput(ControllerInput(buttons: 2))
            try client.step(3)
        }
        try await waitFor("the frontend to complete a counted step") {
            state?.checkpoint == 4 && state?.mode == .paused
        }
        XCTAssertEqual(state?.inspection?.index, 4)
        XCTAssertEqual(state?.buttons, 2)
        if environment["MHGU_STUDIO_TEST_RENDERER"] == "1" {
            try await waitFor("a preview through the frontend launcher") { preview != nil }
            let frame = try XCTUnwrap(preview)
            XCTAssertEqual(frame.pixels.count, frame.width * frame.height * 4)
        }

        var movie: Data?
        driver.send { client in
            let data = try client.exportMovie()
            DispatchQueue.main.async { movie = data }
        }
        try await waitFor("the frontend movie export") { movie != nil }
        let data = try XCTUnwrap(movie)
        XCTAssertEqual(data.count, 16 + 3 * 24)
        XCTAssertEqual(Array(data[16..<24]), [2, 0, 0, 0, 0, 0, 0, 0])

        driver.stop()
        try await waitFor("the frontend's game process to exit") { exitStatus != nil }
        XCTAssertEqual(exitStatus, 0)
    }

    func testNativeRuntime() throws {
        let environment = ProcessInfo.processInfo.environment
        guard let executable = environment["MHGU_STUDIO_TEST_GAME"],
              let startingSave = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set MHGU_STUDIO_TEST_GAME and MHGU_STUDIO_TEST_SAVE for the native integration test.")
        }
        let work = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: work) }
        let save = work.appendingPathComponent("save")
        try FileManager.default.copyItem(at: URL(fileURLWithPath: startingSave), to: save)

        let listener = try TASListener()
        let token = "01234567890123456789012345678901"
        let game = Process()
        game.executableURL = URL(fileURLWithPath: executable)
        game.currentDirectoryURL = work
        var variables = environment
        variables["MHGU_TAS_INTERACTIVE"] = "1"
        variables["MHGU_TAS_FRONTEND_PORT"] = String(listener.port)
        variables["MHGU_TAS_FRONTEND_TOKEN"] = token
        variables["MHGU_TAS_FRONTEND_HOST"] = "127.0.0.1"
        variables["MHGU_SAVE_DIR"] = save.path
        variables["MHGU_TAS_BOOT_CHECKPOINTS"] = "200"
        variables.removeValue(forKey: "MHGU_TAS_INPUT_SCRIPT")
        variables.removeValue(forKey: "MHGU_TAS_RECORD_INPUT")
        variables.removeValue(forKey: "MHGU_TAS_REPLAY_TRACE")
        game.environment = variables
        try game.run()
        defer { if game.isRunning { game.terminate() } }
        let client = try listener.accept(token: token, whileRunning: { game.isRunning })

        func waitForState(_ predicate: (SessionState) -> Bool) throws -> SessionState {
            let deadline = DispatchTime.now() + .seconds(120)
            repeat {
                let state = try client.state()
                if predicate(state) { return state }
                Thread.sleep(forTimeInterval: 0.025)
            } while DispatchTime.now() < deadline
            throw ProtocolError.invalidMessage("The expected game state was not reached.")
        }

        XCTAssertEqual(try waitForState { $0.mode == .paused }.checkpoint, 1)
        XCTAssertThrowsError(try client.exportMovie())
        XCTAssertThrowsError(try client.step(200))
        try client.setInput(ControllerInput(buttons: 2, sticks: [-32767, 17000, 0, 0]))
        try client.step(3)
        let stepped = try waitForState { $0.mode == .paused && $0.checkpoint == 4 }
        XCTAssertEqual(stepped.inspection?.index, 4)

        let movie = try client.exportMovie()
        XCTAssertEqual(movie.count, 16 + 3 * 24)
        XCTAssertEqual(Array(movie[16..<24]), [2, 0, 0, 0, 0, 0, 0, 0])
        XCTAssertEqual(Array(movie[24..<32]), [1, 128, 255, 255, 104, 66, 0, 0])

        try client.setInput(ControllerInput())
        try client.resume()
        _ = try waitForState { $0.mode == .running && $0.checkpoint >= 6 }
        try client.pause()
        _ = try waitForState { $0.mode == .paused && $0.checkpoint >= 6 }
        if environment["MHGU_STUDIO_TEST_RENDERER"] == "1" {
            let frame = try XCTUnwrap(client.frame(after: 0))
            XCTAssertGreaterThan(frame.width, 150)
            XCTAssertLessThanOrEqual(frame.width, 960)
            XCTAssertGreaterThan(frame.height, 100)
            XCTAssertEqual(frame.pixels.count, frame.width * frame.height * 4)
            XCTAssertNil(try client.frame(after: frame.number))
        }
        try client.stop()
        let until = DispatchTime.now() + .seconds(15)
        while game.isRunning, DispatchTime.now() < until { Thread.sleep(forTimeInterval: 0.02) }
        XCTAssertFalse(game.isRunning)
        if !game.isRunning { XCTAssertEqual(game.terminationStatus, 0) }
    }
}
