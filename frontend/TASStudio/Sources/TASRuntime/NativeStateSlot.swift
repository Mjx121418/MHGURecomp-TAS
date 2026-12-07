import Foundation
import TASWire

package struct NativeStateSlot {
    package let directory: URL
    let movieStart: MovieStart?
    private static let movieStartName = "movie-start.bin"
    let checkpoint: URL
    let save: URL

    package init(opening directory: URL) throws {
        self.directory = directory
        checkpoint = directory.appendingPathComponent("checkpoint.state")
        save = directory.appendingPathComponent("save", isDirectory: true)
        guard try checkpoint.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true,
              try save.appendingPathComponent("save_0").resourceValues(forKeys: [.isDirectoryKey]).isDirectory == true else {
            throw ProtocolError.invalidMessage("Choose a native TAS state folder.")
        }
        let file = try FileHandle(forReadingFrom: checkpoint)
        defer { try? file.close() }
        guard try file.read(upToCount: 8) == Data("MHGUSTA".utf8) + Data([2]) else {
            throw ProtocolError.invalidMessage("This folder does not contain a native TAS Studio state.")
        }
        let start = directory.appendingPathComponent(Self.movieStartName)
        movieStart = FileManager.default.fileExists(atPath: start.path) ? try MovieStart(contentsOf: start) : nil
    }

    static func write(to destination: URL, from workingSave: URL, movieStart: MovieStart?, connection: TASConnection) throws {
        let files = FileManager.default
        guard !files.fileExists(atPath: destination.path) else {
            throw ProtocolError.invalidMessage("Choose a new name for the native state folder.")
        }
        let staging = destination.deletingLastPathComponent()
            .appendingPathComponent(".MHGUTAS-\(UUID())", isDirectory: true)
        try files.createDirectory(at: staging, withIntermediateDirectories: false,
                                  attributes: [.posixPermissions: 0o700])
        defer { try? files.removeItem(at: staging) }
        try connection.saveState(to: staging.appendingPathComponent("checkpoint.state"))
        try files.copyItem(at: workingSave, to: staging.appendingPathComponent("save", isDirectory: true))
        if let movieStart {
            try movieStart.encode().write(to: staging.appendingPathComponent(Self.movieStartName), options: .atomic)
        }
        try files.moveItem(at: staging, to: destination)
    }
}
