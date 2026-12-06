import Foundation

public enum InputMovie {
    public static func intervalCount(at url: URL) throws -> UInt32 {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let header = try file.read(upToCount: 16) ?? Data()
        return try intervalCount(header: header, byteCount: file.seekToEnd())
    }

    static func intervalCount(header: Data, byteCount: UInt64) throws -> UInt32 {
        guard header.count == 16, header.prefix(8) == Data("MHGUTAS1".utf8),
              header.suffix(4).allSatisfy({ $0 == 0 }) else {
            throw ProtocolError.invalidMessage("Expected an MHGUTAS1 movie.")
        }
        let count = header.withUnsafeBytes { UInt32(littleEndian: $0.loadUnaligned(fromByteOffset: 8, as: UInt32.self)) }
        guard count > 0, byteCount == 16 + UInt64(count) * 24 else {
            throw ProtocolError.invalidMessage("Invalid movie interval count.")
        }
        return count
    }
}
