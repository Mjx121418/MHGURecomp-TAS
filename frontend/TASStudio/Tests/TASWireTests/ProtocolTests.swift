import Foundation
import TASRuntime
import XCTest
@testable import TASWire
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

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
             "canExport":true,"buttons":1,"sticks":[-50,0,0,50],"queuedKeyboard":{"prompt":7,"action":2},
             "inspection":{"index":3,"tick":1280000,"quest_number":425,
                           "players":null,"enemies":[null,{"readable":true,"hp_bits":1350}]}}
            """.utf8)
        let state = try JSONDecoder().decode(SessionState.self, from: data)
        XCTAssertTrue(state.canAdvance)
        XCTAssertFalse(state.canUseSavestates)
        XCTAssertEqual(state.inspection?.questNumber, 425)
        XCTAssertEqual(state.inspection?.enemies?[1]?.hpBits, 1350)
        XCTAssertEqual(state.queuedKeyboard?.prompt, 7)
        XCTAssertEqual(state.queuedKeyboard?.action, .confirm)
        XCTAssertNil(state.inspection?.appliedInput)
        XCTAssertNil(state.inspection?.keyboard)
        XCTAssertNil(state.inspection?.enemies?[1]?.maxHp)
        XCTAssertNil(state.inspection?.enemies?[1]?.buildup)
        XCTAssertNil(state.inspection?.enemies?[1]?.profileRows)

        var native = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        native["supportsSavestates"] = true
        let rows: [[String: Any]] = [["id": "rage", "label": "Rage remaining", "type": "float", "precision": 2]]
        let groups: [[String: Any]] = [["id": "timing", "label": "Timing", "rows": rows]]
        native["inspectorGroups"] = groups
        let nativeState = try JSONDecoder().decode(SessionState.self, from: JSONSerialization.data(withJSONObject: native))
        XCTAssertTrue(nativeState.canUseSavestates)
        XCTAssertEqual(nativeState.inspectorGroups?.first?.rows.first?.type, .float)
        native["pending"] = true
        let busyState = try JSONDecoder().decode(SessionState.self, from: JSONSerialization.data(withJSONObject: native))
        XCTAssertFalse(busyState.canUseSavestates)
    }

    func testRecursiveInspector() throws {
        let data = Data("""
            {"mode":"paused","checkpoint":4,"limit":0,"pending":false,"live":true,
             "canExport":true,"buttons":0,"sticks":[0,0,0,0],
             "inspectorTree":{"root":0,"types":[
               {"fields":[{"id":"monsters","type":1,"view":{"layout":"section","open":false}}]},
               {"target":2},{"element":3,"track":"monster"},
               {"fields":[{"id":"hp","type":4},{"id":"poisoned","type":4}]},
               {"scalar":"integer"}
             ]},
             "inspection":{"index":4,"tick":19200,"rng_draws":{"game":17,"global":2},
                           "profile_tree":{"monsters":[null,{"_lifetime":7,"hp":42,"poisoned":true}]}}}
            """.utf8)
        let state = try JSONDecoder().decode(SessionState.self, from: data)
        let schema = try XCTUnwrap(state.inspectorTree)
        let field = try XCTUnwrap(schema.definition(schema.root)?.fields?.first)
        XCTAssertEqual(field.id, "monsters")
        XCTAssertEqual(field.view?.open, false)
        XCTAssertEqual(schema.definition(field.type)?.track, "monster")
        let sample = try XCTUnwrap(state.inspection?.profileTree)
        XCTAssertNil(sample["monsters"][0]["hp"].integer)
        XCTAssertEqual(sample["monsters"][1]["hp"].integer, 42)
        XCTAssertEqual(sample["monsters"][1]["_lifetime"].integer, 7)
        if case .boolean(true) = sample["monsters"][1]["poisoned"] {} else {
            XCTFail("Expected a typed boolean field")
        }
        XCTAssertEqual(state.inspection?.rngDraws?.game, 17)
    }

    func testExpandedInspection() throws {
        let data = Data("""
            {"index":3,"tick":1280000,"local_slot":0,
             "applied_input":{"interval":1,"buttons":2,"sticks":[-50,0,0,50]},
             "rng_draws":{"game":1,"global":43},
             "keyboard":{"id":14,"max_chars":10,"text":"Mizué"},
             "players":[{"readable":true,"lifetime":1,"hp_bits":100,"motion_rate_bits":1065353216,
                         "melee_attack":{"number":2,"motion_value":30,"opens_in_bits":0,"active_time_bits":1065353216},
                         "command_table":{"table_id":2004,"active":true,"frame_step_bits":[0,1065353216],
                                          "entry_count":2,"matched_entries":[1],"entry_timing_bits":[null,[0,1065353216,1073741824]]}}],
             "enemies":[{"readable":true,"lifetime":2,"network_id":4,"hp_bits":1350,"max_hp":1360,
                         "stamina":710,"max_stamina":1000,
                         "profile_rows":{"monster_timing":{"animation":[38.5],"rage":[1200],
                                                          "fatigue":[600],"trap":[250],"flash":[99.5]},
                                         "status":{"active":[true],"mount":[35,80]}},
                         "buildup":[{"kind":"mount","amount":35,"threshold":80},
                                    {"kind":"paralysis","amount":0,"threshold":125,"active":true}],
                         "parts":[{"slot":2,"remaining":-1,"cycles":3,"sever_remaining":50}]}]}
            """.utf8)
        let inspection = try JSONDecoder().decode(CheckpointState.self, from: data)
        XCTAssertEqual(inspection.localSlot, 0)
        XCTAssertEqual(inspection.appliedInput?.interval, 1)
        XCTAssertEqual(inspection.appliedInput?.sticks, [-50, 0, 0, 50])
        XCTAssertEqual(inspection.rngDraws?.global, 43)
        XCTAssertEqual(inspection.keyboard?.id, 14)
        XCTAssertEqual(inspection.keyboard?.maxChars, 10)
        XCTAssertEqual(inspection.keyboard?.text, "Mizué")
        let hunter = try XCTUnwrap(inspection.players?.first.flatMap { $0 })
        XCTAssertEqual(hunter.hpBits, 100)
        XCTAssertEqual(hunter.motionRateBits.map(Float.init(bitPattern:)), 1)
        XCTAssertEqual(hunter.meleeAttack?.motionValue, 30)
        XCTAssertEqual(hunter.commandTable?.matchedEntries, [1])
        XCTAssertNil(hunter.commandTable?.entryTimingBits?[0])
        XCTAssertEqual(hunter.commandTable?.entryTimingBits?[1], [0, 1065353216, 1073741824])
        let monster = try XCTUnwrap(inspection.enemies?.first.flatMap { $0 })
        XCTAssertEqual(monster.lifetime, 2)
        XCTAssertEqual(monster.networkId, 4)
        XCTAssertEqual(monster.maxHp, 1360)
        XCTAssertEqual(monster.stamina, 710)
        XCTAssertEqual(monster.maxStamina, 1000)
        let timing = try XCTUnwrap(monster.profileRows?["monster_timing"])
        XCTAssertEqual(timing["animation"], [.number(38.5)])
        XCTAssertEqual(timing["rage"], [.number(1200)])
        XCTAssertEqual(timing["fatigue"], [.number(600)])
        XCTAssertEqual(timing["trap"], [.number(250)])
        XCTAssertEqual(timing["flash"], [.number(99.5)])
        XCTAssertEqual(monster.profileRows?["status"]?["active"], [.boolean(true)])
        XCTAssertEqual(monster.profileRows?["status"]?["mount"], [.number(35), .number(80)])
        XCTAssertEqual(monster.buildup?.map(\.kind), ["mount", "paralysis"])
        XCTAssertEqual(monster.buildup?.first?.amount, 35)
        XCTAssertEqual(monster.buildup?.first?.threshold, 80)
        XCTAssertNil(monster.buildup?.first?.active)
        XCTAssertEqual(monster.buildup?.last?.active, true)
        XCTAssertEqual(monster.parts?.first?.remaining, -1)
        XCTAssertEqual(monster.parts?.first?.cycles, 3)
        XCTAssertEqual(monster.parts?.first?.severRemaining, 50)
    }

    func testReplayMovieIntervalCount() throws {
        var header = Data("MHGUTAS1".utf8) + Data([2, 0, 0, 0, 0, 0, 0, 0])
        XCTAssertEqual(try InputMovie.intervalCount(header: header, byteCount: 64), 2)
        XCTAssertThrowsError(try InputMovie.intervalCount(header: header, byteCount: 63))
        header[12] = 1
        XCTAssertThrowsError(try InputMovie.intervalCount(header: header, byteCount: 64))
    }

    @MainActor
    func testVideoExportReportsMissingRuntimeStream() async throws {
        let files = FileManager.default
        let work = files.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try files.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: work) }
        let game = work.appendingPathComponent("game")
        let encoder = work.appendingPathComponent("ffmpeg")
        try Data("#!/bin/sh\nexit 0\n".utf8).write(to: game)
        try Data("#!/bin/sh\n/bin/cat >/dev/null\necho 'No main startcode found.' >&2\nexit 183\n".utf8).write(to: encoder)
        try files.setAttributes([.posixPermissions: 0o700], ofItemAtPath: game.path)
        try files.setAttributes([.posixPermissions: 0o700], ofItemAtPath: encoder.path)
        let output = try VideoOutput(destination: work.appendingPathComponent("replay.mp4"),
                                     environment: ["MHGU_TAS_FFMPEG": encoder.path])

        let driver = LocalSession()
        defer { driver.stop() }
        let exited = expectation(description: "Game and encoder exit without a video stream")
        var message: String?
        driver.start(executable: game, video: output) { event in
            switch event {
            case let .error(error): message = error
            case .exit: exited.fulfill()
            default: XCTFail("Export without a video stream produced an unexpected event")
            }
        }
        await fulfillment(of: [exited], timeout: 10)
        XCTAssertTrue(message?.contains("Rebuild MHGURecomp-TAS") == true)
        XCTAssertFalse(files.fileExists(atPath: output.destination.path))
    }

    @MainActor
    func testVideoExportWithNativeRuntime() async throws {
        var environment = ProcessInfo.processInfo.environment
        guard environment["MHGU_STUDIO_TEST_RENDERER"] == "1",
              let executable = environment["MHGU_STUDIO_TEST_GAME"],
              let save = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set MHGU_STUDIO_TEST_RENDERER, MHGU_STUDIO_TEST_GAME, and MHGU_STUDIO_TEST_SAVE to test video export.")
        }
        let files = FileManager.default
        let work = files.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try files.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: work) }
        let movie = work.appendingPathComponent("input.bin")
        let intervals = 24
        let header = Data("MHGUTAS1".utf8) + Data([UInt8(intervals), 0, 0, 0, 0, 0, 0, 0])
        let start = try MovieStart(epoch: MovieStart.defaultEpoch, saveRoot: URL(fileURLWithPath: save))
        try InputMovie.wrap(header + Data(count: intervals * 24), start: start).write(to: movie)
        environment["MHGU_SAVE_DIR"] = work.appendingPathComponent("missing-save").path
        environment["MHGU_TAS_UNIX_EPOCH"] = "invalid"
        environment["MHGU_TAS_INPUT_SCRIPT"] = movie.path
        environment["MHGU_TAS_BOOT_CHECKPOINTS"] = String(intervals + 1)
        environment["MHGU_NO_PREBUILD"] = "1"
        environment.removeValue(forKey: "MHGU_TAS_RECORD_INPUT")
        environment.removeValue(forKey: "MHGU_TAS_REPLAY_TRACE")
        let destination = work.appendingPathComponent("replay.mp4")
        let output = try VideoOutput(destination: destination, environment: environment)
        let driver = LocalSession()
        defer { driver.stop() }
        let exited = expectation(description: "Native replay and FFmpeg exit")
        var completed: URL?
        var error: String?
        driver.start(executable: URL(fileURLWithPath: executable), environment: environment,
                     isolateSave: true, video: output) { event in
            switch event {
            case let .video(url): completed = url
            case let .error(message): error = message
            case .exit: exited.fulfill()
            default: XCTFail("Video export unexpectedly started an interactive session")
            }
        }
        await fulfillment(of: [exited], timeout: 120)
        XCTAssertNil(error)
        XCTAssertEqual(completed, destination)
        let file = try FileHandle(forReadingFrom: destination)
        defer { try? file.close() }
        XCTAssertEqual(try file.read(upToCount: 8)?.suffix(4), Data("ftyp".utf8))

        let decoder = Process()
        let pcm = Pipe()
        decoder.executableURL = output.ffmpeg
        decoder.arguments = ["-v", "error", "-nostdin", "-i", destination.path,
                             "-map", "0:a:0", "-frames:a", "1", "-f", "s16le", "pipe:1"]
        decoder.standardOutput = pcm
        try decoder.run()
        let samples = try pcm.fileHandleForReading.readToEnd()
        decoder.waitUntilExit()
        XCTAssertEqual(decoder.terminationStatus, 0)
        XCTAssertFalse(samples?.isEmpty ?? true)
    }

    func testSavestateKeepsLongerReplyTimeout() throws {
        let listener = try TASListener()
        let token = "01234567890123456789012345678901"
        #if canImport(Darwin)
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        #else
        let fd = socket(AF_INET, Int32(SOCK_STREAM.rawValue), 0)
        #endif
        guard fd >= 0 else { return XCTFail("Could not open the fixture socket") }
        let peer = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var address = sockaddr_in()
        #if canImport(Darwin)
        address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        #endif
        address.sin_family = sa_family_t(AF_INET)
        address.sin_port = listener.port.bigEndian
        address.sin_addr.s_addr = in_addr_t(INADDR_LOOPBACK).bigEndian
        let connected = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard connected == 0 else { return XCTFail("Could not connect the fixture socket") }
        try peer.write(contentsOf: Data("MHGUTAS1-UI\(token)".utf8))
        let client = try listener.accept(token: token, replyTimeout: 15)
        let slot = URL(fileURLWithPath: "/tmp/sample.mhgu-state")
        let replied = expectation(description: "Fixture sends delayed acknowledgement")
        DispatchQueue.global().async {
            defer { replied.fulfill() }
            do {
                let save = peer.readData(ofLength: 5 + slot.path.utf8.count)
                XCTAssertEqual(save.first, 9)
                try peer.write(contentsOf: Data([0x80, 0, 0, 0, 0]))
                XCTAssertEqual(peer.readData(ofLength: 5), Data([3, 0, 0, 0, 0]))
                try peer.write(contentsOf: Data([0x80, 0]))
                Thread.sleep(forTimeInterval: 4.5)
                try peer.write(contentsOf: Data([0, 0, 0]))
            } catch {
                XCTFail(error.localizedDescription)
            }
        }
        try client.saveState(to: slot)
        try client.pause()
        wait(for: [replied], timeout: 1)
    }

    @MainActor
    func testFrontendSessionWithNativeRuntime() async throws {
        var environment = ProcessInfo.processInfo.environment
        guard let executable = environment["MHGU_STUDIO_TEST_GAME"],
              let startingSave = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set MHGU_STUDIO_TEST_GAME and MHGU_STUDIO_TEST_SAVE to exercise the frontend launcher.")
        }
        let work = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: work) }
        let origin = try MovieStart(epoch: 1_700_000_000, saveRoot: URL(fileURLWithPath: startingSave))
        environment["MHGU_SAVE_DIR"] = startingSave
        environment["MHGU_TAS_UNIX_EPOCH"] = String(origin.epoch)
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
        driver.start(executable: URL(fileURLWithPath: executable), environment: environment, isolateSave: true) { event in
            switch event {
            case let .state(next): state = next
            case let .frame(next): preview = next
            case let .error(message): errorMessage = message
            case let .exit(status): exitStatus = status
            case .video: XCTFail("Interactive test unexpectedly exported a video")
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

        let movie = work.appendingPathComponent("recorded.bin")
        var exported = false
        driver.exportMovie(to: movie) { exported = true }
        try await waitFor("the frontend movie export") { exported }
        let replay = try InputMovie.prepareReplay(at: movie, in: work)
        XCTAssertEqual(replay.start.epoch, origin.epoch)
        XCTAssertEqual(replay.start.system, origin.system)
        XCTAssertEqual(replay.start.backup, origin.backup)
        let data = try Data(contentsOf: replay.input)
        XCTAssertEqual(data.count, 16 + 3 * 24)
        XCTAssertEqual(Array(data[16..<24]), [2, 0, 0, 0, 0, 0, 0, 0])

        driver.stop()
        try await waitFor("the frontend's game process to exit") { exitStatus != nil }
        XCTAssertEqual(exitStatus, 0)
    }

    @MainActor
    func testNativeStateSession() async throws {
        var environment = ProcessInfo.processInfo.environment
        guard let executable = environment["MHGU_STUDIO_TEST_NATIVE_STATE_GAME"],
              let moviePath = environment["MHGU_STUDIO_TEST_NATIVE_STATE_MOVIE"],
              let startingSave = environment["MHGU_STUDIO_TEST_SAVE"] else {
            throw XCTSkip("Set the native state game, movie and starting save to exercise the state launcher.")
        }
        let files = FileManager.default
        let scratch = files.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try files.createDirectory(at: scratch, withIntermediateDirectories: false)
        defer { try? files.removeItem(at: scratch) }
        let movie = try Data(contentsOf: URL(fileURLWithPath: moviePath))
        let checkpoint: UInt64 = 156
        let rendered = environment["MHGU_STUDIO_TEST_RENDERER"] == "1"
        let prefixBytes = 16 + Int(checkpoint - 1) * 24
        XCTAssertGreaterThanOrEqual(movie.count, prefixBytes)
        let origin = try MovieStart(epoch: 1_700_000_000, saveRoot: URL(fileURLWithPath: startingSave))
        let wrapped = scratch.appendingPathComponent("starting-movie.bin")
        try InputMovie.wrap(movie, start: origin).write(to: wrapped)
        environment["MHGU_SAVE_DIR"] = scratch.appendingPathComponent("missing-save").path
        environment["MHGU_TAS_UNIX_EPOCH"] = "0"
        environment["MHGU_NO_AUDIO"] = "1"
        environment["MHGU_TAS_NATIVE_STATE"] = "1"
        environment["MHGU_TAS_INPUT_SCRIPT"] = wrapped.path
        environment["MHGU_TAS_BOOT_CHECKPOINTS"] = String(checkpoint)

        let driver = LocalSession()
        defer { driver.stop() }
        var state: SessionState?
        var frame: PreviewFrame?
        var error: String?
        var exit: Int32?
        func start(_ slot: NativeStateSlot? = nil) {
            state = nil
            frame = nil
            exit = nil
            driver.start(executable: URL(fileURLWithPath: executable), environment: environment,
                         isolateSave: true, nativeState: slot) { event in
                switch event {
                case let .state(next): state = next
                case let .frame(next): frame = next
                case let .error(message): error = message
                case let .exit(status): exit = status
                case .video: XCTFail("The state session exported video")
                }
            }
        }
        func waitFor(_ description: String, _ ready: () -> Bool) async throws {
            let deadline = DispatchTime.now() + .seconds(120)
            while !ready() {
                if let error { throw ProtocolError.invalidMessage(error) }
                if DispatchTime.now() >= deadline { throw ProtocolError.invalidMessage("Timed out waiting for \(description).") }
                try await Task.sleep(nanoseconds: 25_000_000)
            }
        }
        func save(_ name: String) async throws -> NativeStateSlot {
            let url = scratch.appendingPathComponent(name)
            var result: Result<Void, Error>?
            driver.saveState(to: url) { result = $0 }
            try await waitFor("the native state folder") { result != nil }
            try XCTUnwrap(result).get()
            return try NativeStateSlot(opening: url)
        }

        start()
        try await waitFor("checkpoint 1") { state?.canUseSavestates == true && state?.checkpoint == 1 }
        driver.send { try $0.step(UInt32(checkpoint - 1)) }
        try await waitFor("the title checkpoint") {
            state?.canUseSavestates == true && state?.checkpoint == checkpoint && (!rendered || frame != nil)
        }
        let applied = state?.inspection?.appliedInput?.sticks
        let slot = try await save("title.mhgu-state")
        let checkpointBackup = slot.directory.appendingPathComponent("save/save_0/system_backup")
        if files.fileExists(atPath: checkpointBackup.path) { try files.removeItem(at: checkpointBackup) }
        let savedFrame = frame
        driver.stop()
        try await waitFor("the first process to exit") { exit != nil }
        XCTAssertEqual(exit, 0)

        start(slot)
        try await waitFor("the restored checkpoint") {
            state?.canUseSavestates == true && state?.checkpoint == checkpoint && (!rendered || frame != nil)
        }
        XCTAssertEqual(state?.live, true)
        XCTAssertEqual(state?.inspection?.appliedInput?.sticks, applied)
        XCTAssertEqual(frame?.pixels, savedFrame?.pixels)
        _ = try await save("restored-title.mhgu-state")
        driver.send { try $0.step(4) }
        try await waitFor("four frames of live recording") {
            state?.canUseSavestates == true && state?.checkpoint == checkpoint + 4
        }
        let continued = scratch.appendingPathComponent("continued.bin")
        var didExport = false
        driver.exportMovie(to: continued) { didExport = true }
        try await waitFor("an export with the saved movie prefix") { didExport }
        let unpacked = try InputMovie.prepareReplay(at: continued, in: scratch)
        let exported = try Data(contentsOf: unpacked.input)
        XCTAssertEqual(unpacked.start.epoch, origin.epoch)
        XCTAssertEqual(unpacked.start.system, origin.system)
        XCTAssertEqual(unpacked.start.backup, origin.backup)
        XCTAssertEqual(exported.count, prefixBytes + 4 * 24)
        XCTAssertEqual(exported.dropFirst(16).prefix(prefixBytes - 16), movie.dropFirst(16).prefix(prefixBytes - 16))
        driver.stop()
        try await waitFor("the restored process to exit") { exit != nil }
        XCTAssertEqual(exit, 0)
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

        let initial = try waitForState { $0.mode == .paused }
        XCTAssertEqual(initial.checkpoint, 1)
        XCTAssertNil(initial.inspection?.appliedInput)
        XCTAssertThrowsError(try client.exportMovie())
        XCTAssertThrowsError(try client.step(200))
        try client.setInput(ControllerInput(buttons: 2, sticks: [-32767, 17000, 0, 0]))
        try client.step(3)
        let stepped = try waitForState { $0.mode == .paused && $0.checkpoint == 4 }
        XCTAssertEqual(stepped.inspection?.index, 4)
        XCTAssertEqual(stepped.inspection?.appliedInput?.interval, 2)
        XCTAssertEqual(stepped.inspection?.appliedInput?.buttons, 2)
        XCTAssertEqual(stepped.inspection?.appliedInput?.sticks, [-32767, 17000, 0, 0])
        try client.setInput(ControllerInput(buttons: 1))
        let staged = try client.state()
        XCTAssertEqual(staged.buttons, 1)
        XCTAssertEqual(staged.inspection?.appliedInput?.buttons, 2)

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
