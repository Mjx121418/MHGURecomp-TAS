import Darwin
import Foundation

struct LauncherError: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }

    static func system(_ operation: String) -> LauncherError {
        LauncherError("\(operation): \(String(cString: strerror(errno)))")
    }
}

// Runs on a worker while Virtualization callbacks run on the main queue.
enum SocketIO {
    static func connectToFrontend(port: UInt16) throws -> Int32 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw LauncherError.system("Opening the TAS Studio connection") }
        do {
            var address = sockaddr_in()
            address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            address.sin_family = sa_family_t(AF_INET)
            address.sin_port = port.bigEndian
            address.sin_addr.s_addr = in_addr_t(INADDR_LOOPBACK).bigEndian
            let result = withUnsafePointer(to: &address) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
            guard result == 0 else { throw LauncherError.system("Connecting to TAS Studio") }
            try configure(fd, timeout: 15)
            var one: Int32 = 1
            setsockopt(fd, Int32(IPPROTO_TCP), TCP_NODELAY, &one, socklen_t(MemoryLayout<Int32>.size))
            return fd
        } catch {
            close(fd)
            throw error
        }
    }

    static func configure(_ fd: Int32, timeout seconds: Int) throws {
        var one: Int32 = 1
        var timeout = timeval(tv_sec: seconds, tv_usec: 0)
        guard setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size)) == 0,
              setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size)) == 0 else {
            throw LauncherError.system("Configuring the TAS socket")
        }
    }

    private static func wait(_ fd: Int32, for events: Int16, timeoutMS: Int32) throws {
        var socket = pollfd(fd: fd, events: events, revents: 0)
        while true {
            let ready = poll(&socket, 1, timeoutMS)
            if ready == 0 { throw LauncherError("Timed out waiting for the TAS socket.") }
            if ready > 0 { return }
            if errno != EINTR { throw LauncherError.system("Waiting for the TAS socket") }
        }
    }

    static func read(_ fd: Int32, count: Int, allowEOF: Bool = false, timeoutMS: Int32 = -1) throws -> Data? {
        var data = Data(count: count)
        let received = try data.withUnsafeMutableBytes { bytes in
            var offset = 0
            while offset < count {
                try wait(fd, for: Int16(POLLIN), timeoutMS: timeoutMS)
                let received = Darwin.read(fd, bytes.baseAddress!.advanced(by: offset), count - offset)
                if received < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) { continue }
                if received < 0 { throw LauncherError.system("Reading a TAS message") }
                if received == 0 { break }
                offset += received
            }
            return offset
        }
        if received == 0 && count > 0 && allowEOF { return nil }
        guard received == count else { throw LauncherError("The TAS peer closed an incomplete message.") }
        return data
    }

    static func write(_ fd: Int32, _ data: Data, chunkSize: Int = .max) throws {
        try data.withUnsafeBytes { bytes in
            var offset = 0
            while offset < bytes.count {
                try wait(fd, for: Int16(POLLOUT), timeoutMS: 15_000)
                let length = Darwin.write(fd, bytes.baseAddress!.advanced(by: offset), min(chunkSize, bytes.count - offset))
                if length < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) { continue }
                guard length > 0 else { throw LauncherError.system("Writing a TAS message") }
                offset += length
            }
        }
    }
}

struct Packet: Sendable {
    let kind: UInt8
    let body: Data

    static let status: UInt8 = 1
    static let stop: UInt8 = 8
    static let save: UInt8 = 9
    static let load: UInt8 = 10
    static let snapshotReady: UInt8 = 11
    static let startingSave: UInt8 = 12
    static let startingEpoch: UInt8 = 14
    static let movieStart: UInt8 = 15
    static let keyboard: UInt8 = 16
    static let stateReply: UInt8 = 0x82
    static let errorReply: UInt8 = 0x81
    static let ok = Packet(0x80)

    init(_ kind: UInt8, _ body: Data = Data()) { self.kind = kind; self.body = body }

    static func setStartingEpoch(_ text: String) throws -> Packet {
        guard let epoch = UInt64(text) else { throw LauncherError("Invalid initial TAS system time.") }
        var value = epoch.bigEndian
        return Packet(startingEpoch, withUnsafeBytes(of: &value) { Data($0) })
    }

    static func startingSave(in path: String) throws -> Packet {
        guard path.hasPrefix("/") else {
            throw LauncherError("MHGU_TAS_VZ_SAVE_DIR must be the absolute path to the directory containing save_0.")
        }
        let root = URL(fileURLWithPath: path, isDirectory: true)
        let nested = root.appendingPathComponent("save_0", isDirectory: true)
        let slot = FileManager.default.fileExists(atPath: nested.appendingPathComponent("system").path) ? nested : root
        func read(_ file: URL) throws -> Data {
            let limit = 16 << 20
            let file = file.resolvingSymlinksInPath()
            let values = try file.resourceValues(forKeys: [.isRegularFileKey])
            guard values.isRegularFile == true else { throw LauncherError("Expected a regular file at \(file.path).") }
            let handle = try FileHandle(forReadingFrom: file)
            defer { try? handle.close() }
            guard let data = try handle.read(upToCount: limit + 1), !data.isEmpty, data.count <= limit else {
                throw LauncherError("The save file \(file.path) must be between 1 byte and 16 MiB.")
            }
            return data
        }

        let system = try read(slot.appendingPathComponent("system"))
        let backup = slot.appendingPathComponent("system_backup")
        var length = UInt32(system.count).bigEndian
        var body = withUnsafeBytes(of: &length) { Data($0) }
        body.append(system)
        if FileManager.default.fileExists(atPath: backup.path) { body.append(try read(backup)) }
        return Packet(startingSave, body)
    }

    static func read(from fd: Int32, limit: Int, timeoutMS: Int32 = -1) throws -> Packet? {
        guard let header = try SocketIO.read(fd, count: 5, allowEOF: true, timeoutMS: timeoutMS) else { return nil }
        let length = header.dropFirst().reduce(0) { ($0 << 8) | Int($1) }
        guard length <= limit else { throw LauncherError("The TAS message exceeds the allowed size.") }
        guard let body = try SocketIO.read(fd, count: length, timeoutMS: timeoutMS) else {
            throw LauncherError("Missing TAS message body.")
        }
        return Packet(header[0], body)
    }

    func write(to fd: Int32) throws {
        var length = UInt32(body.count).bigEndian
        var header = Data([kind])
        withUnsafeBytes(of: &length) { header.append(contentsOf: $0) }
        try SocketIO.write(fd, header)
        // Keep save uploads within the virtio socket's packet buffers.
        try SocketIO.write(fd, body, chunkSize: kind == Self.startingSave ? 16 << 10 : .max)
    }

    static func error(_ error: Error) -> Packet {
        Packet(errorReply, Data(error.localizedDescription.utf8))
    }
}
