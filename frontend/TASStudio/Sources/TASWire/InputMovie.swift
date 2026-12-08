import Foundation

public enum InputMovie {
    private static let containerMagic = Data("MHGUTAS2".utf8)
    private static let maxInputBytes = 64 << 20

    public static func intervalCount(at url: URL) throws -> UInt32 {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        return try inspect(file).count
    }

    package static func hasStartingData(at url: URL) throws -> Bool {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        return try inspect(file).startSize > 0
    }

    private static func inspect(_ file: FileHandle) throws -> (count: UInt32, startSize: Int, inputSize: Int) {
        let header = try file.read(upToCount: 16) ?? Data()
        let bytes = try file.seekToEnd()
        if header.prefix(8) != containerMagic {
            return (try intervalCount(header: header, byteCount: bytes), 0, Int(bytes))
        }
        guard header.count == 16 else { throw ProtocolError.invalidMessage("Incomplete MHGUTAS2 header.") }
        let startSize = Int(header.littleEndian(UInt32.self, at: 8))
        let inputSize = Int(header.littleEndian(UInt32.self, at: 12))
        guard (MovieStart.headerSize...MovieStart.encodedLimit).contains(startSize),
              (16...maxInputBytes).contains(inputSize), bytes == UInt64(16 + startSize + inputSize) else {
            throw ProtocolError.invalidMessage("Invalid MHGUTAS2 section lengths.")
        }
        try file.seek(toOffset: UInt64(16 + startSize))
        let input = try file.read(upToCount: 16) ?? Data()
        return (try intervalCount(header: input, byteCount: UInt64(inputSize)), startSize, inputSize)
    }

    /// Unpack the frontend container. Raw input streams can go directly to the runtime.
    package static func prepareReplay(at url: URL, in directory: URL) throws -> (input: URL, start: MovieStart?) {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let layout = try inspect(file)
        guard layout.startSize > 0 else { return (url, nil) }
        try file.seek(toOffset: 16)
        guard let metadata = try file.read(upToCount: layout.startSize), metadata.count == layout.startSize,
              let input = try file.read(upToCount: layout.inputSize), input.count == layout.inputSize else {
            throw ProtocolError.invalidMessage("The movie changed while it was being read.")
        }
        let start = try MovieStart(encoded: metadata)
        let target = directory.appendingPathComponent("input-script.bin")
        try input.write(to: target, options: .atomic)
        return (target, start)
    }

    package static func wrap(_ input: Data, start: MovieStart) throws -> Data {
        guard input.count <= maxInputBytes else { throw ProtocolError.invalidMessage("The input stream exceeds 64 MiB.") }
        _ = try intervalCount(header: input.prefix(16), byteCount: UInt64(input.count))
        let metadata = try start.encode()
        var movie = containerMagic
        movie.appendLittleEndian(UInt32(metadata.count))
        movie.appendLittleEndian(UInt32(input.count))
        movie.append(metadata)
        movie.append(input)
        return movie
    }

    static func intervalCount(header: Data, byteCount: UInt64) throws -> UInt32 {
        guard header.count == 16 else {
            throw ProtocolError.invalidMessage("Incomplete movie input header.")
        }
        let count = header.littleEndian(UInt32.self, at: 8)
        let eventBytes = UInt64(header.littleEndian(UInt32.self, at: 12))
        let magic = header.prefix(8)
        let legacy = magic == Data("MHGUTAS1".utf8) && eventBytes == 0
        let keyboard = magic == Data("MHGUINP2".utf8) && eventBytes >= 16 && byteCount <= maxInputBytes
        guard (legacy || keyboard), count > 0, byteCount == 16 + UInt64(count) * 24 + eventBytes else {
            throw ProtocolError.invalidMessage("Invalid movie input header or section lengths.")
        }
        return count
    }
}
