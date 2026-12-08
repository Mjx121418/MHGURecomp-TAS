import Foundation
import XCTest
@testable import TASWire

final class MovieTests: XCTestCase {
    func testEmbeddedStartingSaveRoundTrip() throws {
        let work = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: work) }

        let input = Data("MHGUTAS1".utf8) + Data([1, 0, 0, 0]) + Data(count: 4 + 24)
        let system = Data((0..<64).map(UInt8.init))
        var backup = system
        backup.replaceSubrange(0x14..<0x18, with: [0x92, 0x9b, 0x81, 0xd0])
        let start = try MovieStart(epoch: 1_700_000_000, system: system, backup: backup)
        let encoded = try start.encode()
        XCTAssertEqual(encoded.littleEndian(UInt32.self, at: 24), 1)
        let movie = work.appendingPathComponent("recording.bin")
        try InputMovie.wrap(input, start: start).write(to: movie)
        XCTAssertTrue(try InputMovie.hasStartingData(at: movie))
        XCTAssertEqual(try InputMovie.intervalCount(at: movie), 1)
        let replay = try InputMovie.prepareReplay(at: movie, in: work)
        XCTAssertEqual(try Data(contentsOf: replay.input), input)
        let decoded = try XCTUnwrap(replay.start)
        XCTAssertEqual(decoded.epoch, start.epoch)
        let save = work.appendingPathComponent("save")
        try decoded.writeSave(to: save)
        XCTAssertEqual(try Data(contentsOf: save.appendingPathComponent("save_0/system")), system)
        XCTAssertEqual(try Data(contentsOf: save.appendingPathComponent("save_0/system_backup")), backup)
    }

    func testMissingAndDifferentBackups() throws {
        let system = Data(repeating: 1, count: 64)
        let backup = Data(repeating: 2, count: 64)
        for files in [(Data(), Data()), (system, Data()), (system, backup)] {
            let start = try MovieStart(epoch: 0, system: files.0, backup: files.1)
            let encoded = try start.encode()
            XCTAssertEqual(encoded.littleEndian(UInt32.self, at: 24), 0)
            let decoded = try MovieStart(encoded: encoded)
            XCTAssertEqual(decoded.epoch, 0)
            XCTAssertEqual(decoded.system, files.0)
            XCTAssertEqual(decoded.backup, files.1)
            XCTAssertThrowsError(try MovieStart(encoded: encoded + Data([0])))
        }
    }

    func testVMSeedUsesBothFilesAndEpoch() throws {
        var reply = Data()
        reply.appendBigEndian(UInt64(1_700_000_000))
        reply.appendBigEndian(UInt32(2))
        reply.appendBigEndian(UInt32(3))
        reply.append(contentsOf: [1, 2, 3, 4, 5])
        let start = try MovieStart(vmReply: reply)
        XCTAssertEqual(start.epoch, 1_700_000_000)
        XCTAssertEqual(start.system, Data([1, 2]))
        XCTAssertEqual(start.backup, Data([3, 4, 5]))
        XCTAssertThrowsError(try MovieStart(vmReply: reply.dropLast()))
    }

    func testKeyboardStreamInMovie() throws {
        let work = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: work, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: work) }

        let text = Data("狩人".utf8)
        var input = Data("MHGUINP2".utf8)
        input.appendLittleEndian(UInt32(1))
        input.appendLittleEndian(UInt32(16 + text.count))
        input.append(Data(count: 24))
        for value in [0, 1, UInt32(SoftwareKeyboardAction.confirm.rawValue), UInt32(text.count)] {
            input.appendLittleEndian(value)
        }
        input.append(text)
        let movie = work.appendingPathComponent("recording.bin")
        let start = try MovieStart(epoch: MovieStart.defaultEpoch)
        try InputMovie.wrap(input, start: start).write(to: movie)
        XCTAssertEqual(try InputMovie.intervalCount(at: movie), 1)
        XCTAssertEqual(try Data(contentsOf: InputMovie.prepareReplay(at: movie, in: work).input), input)
        XCTAssertThrowsError(try InputMovie.wrap(input.dropLast(), start: start))
    }

    func testLegacyMovieAndInvalidContainerLength() throws {
        let file = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: file) }
        let input = Data("MHGUTAS1".utf8) + Data([1, 0, 0, 0]) + Data(count: 4 + 24)
        try input.write(to: file)
        XCTAssertEqual(try InputMovie.intervalCount(at: file), 1)
        let replay = try InputMovie.prepareReplay(at: file, in: file.deletingLastPathComponent())
        XCTAssertEqual(replay.input, file)
        XCTAssertNil(replay.start)

        let start = try MovieStart(epoch: MovieStart.defaultEpoch)
        let movie = try InputMovie.wrap(input, start: start)
        try movie.dropLast().write(to: file)
        XCTAssertThrowsError(try InputMovie.intervalCount(at: file))
    }
}
