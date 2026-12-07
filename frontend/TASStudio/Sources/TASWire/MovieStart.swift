import CZlib
import Foundation

/// The save and clock at boot, before the first recorded input.
package struct MovieStart {
    static let fileLimit = 16 << 20
    static let headerSize = 32
    static let encodedLimit = headerSize + Int(compressBound(uLong(2 * fileLimit)))
    static let magic = Data("MHGUINI1".utf8)
    package static let defaultEpoch: Int64 = 946_684_800
    package static let maxEpoch = Int64.max - Int64((UInt64.max - 1) / 19_200_000)

    package let epoch: Int64
    let system: Data
    let backup: Data

    package init(epoch: Int64, system: Data = Data(), backup: Data = Data()) throws {
        guard (0...Self.maxEpoch).contains(epoch),
              system.count <= Self.fileLimit, backup.count <= Self.fileLimit else {
            throw ProtocolError.invalidMessage("Invalid initial time or starting save size.")
        }
        self.epoch = epoch
        self.system = system
        self.backup = backup
    }

    package init(epoch: Int64, saveRoot: URL?) throws {
        guard let saveRoot else {
            try self.init(epoch: epoch)
            return
        }
        let nested = saveRoot.appendingPathComponent("save_0", isDirectory: true)
        let slot = FileManager.default.fileExists(atPath: nested.appendingPathComponent("system").path) ? nested : saveRoot
        let system = try Self.readSave(slot.appendingPathComponent("system"))
        let backupFile = slot.appendingPathComponent("system_backup")
        let backup = FileManager.default.fileExists(atPath: backupFile.path) ? try Self.readSave(backupFile) : Data()
        try self.init(epoch: epoch, system: system, backup: backup)
    }

    private static func readSave(_ url: URL) throws -> Data {
        let path = url.resolvingSymlinksInPath()
        let values = try path.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey])
        guard values.isRegularFile == true, let size = values.fileSize, size > 0, size <= fileLimit else {
            throw ProtocolError.invalidMessage("The save file \(url.lastPathComponent) must be between 1 byte and 16 MiB.")
        }
        let file = try FileHandle(forReadingFrom: path)
        defer { try? file.close() }
        let data = try file.read(upToCount: fileLimit + 1) ?? Data()
        guard data.count == size else {
            throw ProtocolError.invalidMessage("The selected save changed while it was being read.")
        }
        return data
    }

    package func writeSave(to root: URL) throws {
        let slot = root.appendingPathComponent("save_0", isDirectory: true)
        try FileManager.default.createDirectory(at: slot, withIntermediateDirectories: true)
        if !system.isEmpty { try system.write(to: slot.appendingPathComponent("system"), options: .atomic) }
        if !backup.isEmpty { try backup.write(to: slot.appendingPathComponent("system_backup"), options: .atomic) }
    }

    // The backup key occupies bytes 0x14 through 0x17. Verify every other byte before sharing the payload.
    package func encode() throws -> Data {
        let shared = system.count >= 0x24 && system.count == backup.count &&
                     system.prefix(0x14) == backup.prefix(0x14) && system.dropFirst(0x18) == backup.dropFirst(0x18)
        var data = Self.magic
        data.appendLittleEndian(UInt64(epoch))
        data.appendLittleEndian(UInt32(system.count))
        data.appendLittleEndian(UInt32(backup.count))
        data.appendLittleEndian(UInt32(shared ? 1 : 0))
        data.append(shared ? backup.subdata(in: 0x14..<0x18) : Data(count: 4))
        let plain = shared ? system : system + backup
        guard !plain.isEmpty else { return data }
        var size = compressBound(uLong(plain.count))
        var packed = Data(count: Int(size))
        let status = packed.withUnsafeMutableBytes { destination in
            plain.withUnsafeBytes { source in
                compress2(destination.bindMemory(to: Bytef.self).baseAddress, &size,
                          source.bindMemory(to: Bytef.self).baseAddress, uLong(plain.count), Z_DEFAULT_COMPRESSION)
            }
        }
        guard status == Z_OK else { throw ProtocolError.invalidMessage("Could not compress the starting save.") }
        data.append(packed.prefix(Int(size)))
        return data
    }

    package init(encoded data: Data) throws {
        let invalid = ProtocolError.invalidMessage("Invalid starting save data in the TAS movie or state.")
        guard data.count >= Self.headerSize, data.count <= Self.encodedLimit, data.prefix(8) == Self.magic else {
            throw invalid
        }
        let epoch = data.littleEndian(UInt64.self, at: 8)
        let systemSize = Int(data.littleEndian(UInt32.self, at: 16))
        let backupSize = Int(data.littleEndian(UInt32.self, at: 20))
        let shared = data.littleEndian(UInt32.self, at: 24)
        guard epoch <= UInt64(Self.maxEpoch), systemSize <= Self.fileLimit, backupSize <= Self.fileLimit,
              (shared == 0 && data[28..<32].allSatisfy { $0 == 0 }) ||
              (shared == 1 && systemSize >= 0x24 && systemSize == backupSize) else { throw invalid }
        let plainSize = shared == 1 ? systemSize : systemSize + backupSize
        let packed = data.dropFirst(Self.headerSize)
        if plainSize == 0 {
            guard packed.isEmpty else { throw invalid }
            try self.init(epoch: Int64(epoch))
            return
        }
        var size = uLong(plainSize)
        var packedSize = uLong(packed.count)
        var plain = Data(count: plainSize)
        let status = plain.withUnsafeMutableBytes { destination in
            packed.withUnsafeBytes { source in
                uncompress2(destination.bindMemory(to: Bytef.self).baseAddress, &size,
                            source.bindMemory(to: Bytef.self).baseAddress, &packedSize)
            }
        }
        guard status == Z_OK, size == plainSize, packedSize == packed.count else { throw invalid }
        let system = Data(plain.prefix(systemSize))
        var backup = shared == 1 ? system : Data(plain.dropFirst(systemSize))
        if shared == 1 { backup.replaceSubrange(0x14..<0x18, with: data[28..<32]) }
        try self.init(epoch: Int64(epoch), system: system, backup: backup)
    }

    package init(contentsOf url: URL) throws {
        guard try url.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
            throw ProtocolError.invalidMessage("Expected a starting save data file.")
        }
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        try self.init(encoded: file.read(upToCount: Self.encodedLimit + 1) ?? Data())
    }

    init(vmReply data: Data) throws {
        guard data.count >= 16 else { throw ProtocolError.invalidMessage("Invalid VM starting save reply.") }
        let epoch = data.bigEndian(UInt64.self, at: 0)
        let systemSize = Int(data.bigEndian(UInt32.self, at: 8))
        let backupSize = Int(data.bigEndian(UInt32.self, at: 12))
        guard epoch <= UInt64(Self.maxEpoch), systemSize <= Self.fileLimit, backupSize <= Self.fileLimit,
              data.count == 16 + systemSize + backupSize else {
            throw ProtocolError.invalidMessage("Invalid VM starting save reply.")
        }
        try self.init(epoch: Int64(epoch), system: Data(data[16..<(16 + systemSize)]),
                      backup: Data(data.suffix(backupSize)))
    }
}

extension Data {
    mutating func appendLittleEndian<T: FixedWidthInteger>(_ value: T) {
        var little = value.littleEndian
        Swift.withUnsafeBytes(of: &little) { append(contentsOf: $0) }
    }

    func littleEndian<T: FixedWidthInteger>(_ type: T.Type, at offset: Int) -> T {
        withUnsafeBytes { T(littleEndian: $0.loadUnaligned(fromByteOffset: offset, as: type)) }
    }
}
