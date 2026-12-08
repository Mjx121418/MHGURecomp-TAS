import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

private enum Command: UInt8 {
    case state = 1, frame, pause, resume, step, input, export, stop
    case saveState, loadState
    case recordFromHere = 13
    case movieStart = 15
    case keyboard = 16
}

private enum Reply: UInt8 {
    case ok = 0x80, error, state, frame, movie, movieStart
}

/// A connected version 1 peer. Calls run serially on the frontend's I/O queue.
public final class TASConnection {
    fileprivate static let greeting = Data("MHGUTAS1-UI".utf8)
    private static let maxReply = 64 << 20
    private let descriptor: Int32
    private let replyTimeout: Int
    private var readTimeout = 4

    fileprivate init(descriptor: Int32, replyTimeout: Int) {
        self.descriptor = descriptor
        self.replyTimeout = replyTimeout
    }

    deinit { close(descriptor) }

    private func read(_ count: Int) throws -> Data {
        var result = Data(count: count)
        try result.withUnsafeMutableBytes { buffer in
            var offset = 0
            while offset < count {
                let n = recv(descriptor, buffer.baseAddress!.advanced(by: offset), count - offset, 0)
                if n == 0 { throw ProtocolError.disconnected }
                if n < 0 {
                    let code = errno
                    if code == EINTR { continue }
                    if code == EAGAIN || code == EWOULDBLOCK { throw ProtocolError.replyTimeout(readTimeout) }
                    throw ProtocolError.system("Reading from the game", code)
                }
                offset += n
            }
        }
        return result
    }

    private func write(_ data: Data) throws {
        #if canImport(Darwin)
        let flags: Int32 = 0
        #else
        let flags = Int32(MSG_NOSIGNAL)
        #endif
        try data.withUnsafeBytes { buffer in
            var offset = 0
            while offset < buffer.count {
                let n = send(descriptor, buffer.baseAddress!.advanced(by: offset), buffer.count - offset, flags)
                if n == 0 { throw ProtocolError.disconnected }
                if n < 0 {
                    if errno == EINTR { continue }
                    throw ProtocolError.system("Writing to the game", errno)
                }
                offset += n
            }
        }
    }

    fileprivate func identify(token: String) throws {
        let expected = Self.greeting + Data(token.utf8)
        guard try read(expected.count) == expected else {
            throw ProtocolError.invalidMessage("Game protocol version or session token did not match.")
        }
    }

    private func exchange(_ command: Command, _ payload: Data = Data()) throws -> (Reply, Data) {
        var request = Data([command.rawValue])
        request.appendBigEndian(UInt32(payload.count))
        request.append(payload)
        try write(request)

        let header = try read(5)
        let size = Int(header.bigEndian(UInt32.self, at: 1))
        guard let kind = Reply(rawValue: header[0]), size <= Self.maxReply else {
            throw ProtocolError.invalidMessage("Invalid game reply.")
        }
        let content = try read(size)
        if kind == .error {
            throw ProtocolError.rejected(String(decoding: content, as: UTF8.self))
        }
        return (kind, content)
    }

    private func expectOK(_ command: Command, _ payload: Data = Data()) throws {
        let (kind, body) = try exchange(command, payload)
        guard kind == .ok, body.isEmpty else {
            throw ProtocolError.invalidMessage("Expected a command acknowledgement.")
        }
    }

    public func state() throws -> SessionState {
        try readState(.state)
    }

    public func recordFromHere() throws -> SessionState {
        try readState(.recordFromHere)
    }

    private func readState(_ command: Command) throws -> SessionState {
        let (kind, body) = try exchange(command)
        guard kind == .state else { throw ProtocolError.invalidMessage("Expected session state.") }
        return try JSONDecoder().decode(SessionState.self, from: body)
    }

    public func frame(after number: UInt64) throws -> PreviewFrame? {
        var payload = Data()
        payload.appendBigEndian(number)
        let (kind, body) = try exchange(.frame, payload)
        if kind == .ok, body.isEmpty { return nil }
        guard kind == .frame else { throw ProtocolError.invalidMessage("Expected a preview frame.") }
        return try PreviewFrame(payload: body)
    }

    public func pause() throws { try expectOK(.pause) }
    public func resume() throws { try expectOK(.resume) }
    public func stop() throws { try expectOK(.stop) }

    public func step(_ frames: UInt32) throws {
        var payload = Data()
        payload.appendBigEndian(frames)
        try expectOK(.step, payload)
    }

    public func setInput(_ input: ControllerInput) throws {
        try expectOK(.input, input.encode())
    }

    public func setKeyboard(prompt: UInt32, action: SoftwareKeyboardAction?, text: String) throws {
        let bytes = action == .change || action == .confirm ? Data(text.utf8) : Data()
        guard prompt != 0, bytes.count < 2000, !bytes.contains(where: { $0 < 0x20 || $0 == 0x7f }) else {
            throw ProtocolError.rejected("Use up to 1,999 bytes of text without line breaks or control characters.")
        }
        var payload = Data()
        payload.appendBigEndian(prompt)
        payload.append(action?.rawValue ?? 0)
        payload.append(bytes)
        try expectOK(.keyboard, payload)
    }

    public func saveState(to url: URL) throws { try transferState(.saveState, url) }
    public func loadState(from url: URL) throws { try transferState(.loadState, url) }

    private func transferState(_ command: Command, _ url: URL) throws {
        let path = Data(url.path.utf8)
        guard url.isFileURL, !path.isEmpty, path.count <= 4096 else {
            throw ProtocolError.invalidMessage("Choose a local savestate path.")
        }
        try setReadTimeout(seconds: 300)
        defer { try? setReadTimeout(seconds: replyTimeout) }
        try expectOK(command, path)
    }

    fileprivate func setReadTimeout(seconds: Int) throws {
        var timeout = timeval(tv_sec: seconds, tv_usec: 0)
        guard setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                         socklen_t(MemoryLayout<timeval>.size)) == 0 else {
            throw ProtocolError.system("Setting the TAS connection timeout", errno)
        }
        readTimeout = seconds
    }

    public func exportMovie() throws -> Data {
        let (kind, body) = try exchange(.export)
        guard kind == .movie else {
            throw ProtocolError.invalidMessage("Expected a movie input stream.")
        }
        _ = try InputMovie.intervalCount(header: body.prefix(16), byteCount: UInt64(body.count))
        return body
    }

    package func movieStart() throws -> MovieStart? {
        do {
            let (kind, body) = try exchange(.movieStart)
            if kind == .ok, body.isEmpty { return nil }
            guard kind == .movieStart else {
                throw ProtocolError.invalidMessage("Expected the VM's starting movie data.")
            }
            return try MovieStart(vmReply: body)
        } catch ProtocolError.rejected(let message) where message == "Invalid command or payload length." ||
                                                           message == "Unknown TAS frontend command." {
            return nil
        }
    }
}

/// Binds only to loopback. The game or a trusted VM transport connects to this listener.
public final class TASListener {
    private let descriptor: Int32
    public let port: UInt16

    public init() throws {
        #if canImport(Darwin)
        let stream = SOCK_STREAM
        #else
        let stream = Int32(SOCK_STREAM.rawValue)
        #endif
        let fd = socket(AF_INET, stream, 0)
        guard fd >= 0 else { throw ProtocolError.system("Opening the TAS listener", errno) }
        do {
            var address = sockaddr_in()
            address.sin_family = sa_family_t(AF_INET)
            #if canImport(Darwin)
            address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            #endif
            _ = inet_pton(AF_INET, "127.0.0.1", &address.sin_addr)
            var size = socklen_t(MemoryLayout<sockaddr_in>.size)
            let bound = withUnsafePointer(to: &address) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, size) }
            }
            guard bound == 0, listen(fd, 2) == 0 else {
                throw ProtocolError.system("Binding the TAS listener", errno)
            }
            let named = withUnsafeMutablePointer(to: &address) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &size) }
            }
            guard named == 0 else { throw ProtocolError.system("Reading the TAS listener address", errno) }
            descriptor = fd
            port = UInt16(bigEndian: address.sin_port)
        } catch {
            close(fd)
            throw error
        }
    }

    deinit { close(descriptor) }

    public func accept(token: String, timeout: Int = 15, replyTimeout: Int = 4,
                       whileRunning: () -> Bool = { true }) throws -> TASConnection {
        guard token.utf8.count == 32 else { throw ProtocolError.invalidMessage("Expected a 32-byte session token.") }
        let until = DispatchTime.now() + .seconds(timeout)
        while DispatchTime.now() < until {
            guard whileRunning() else { throw ProtocolError.disconnected }
            var watch = pollfd(fd: descriptor, events: Int16(POLLIN), revents: 0)
            let ready = poll(&watch, 1, 100)
            if ready == 0 || (ready < 0 && errno == EINTR) { continue }
            guard ready > 0 else { throw ProtocolError.system("Waiting for the game connection", errno) }
            #if canImport(Darwin)
            let fd = Darwin.accept(descriptor, nil, nil)
            #else
            let fd = Glibc.accept(descriptor, nil, nil)
            #endif
            if fd < 0 && errno == EINTR { continue }
            guard fd >= 0 else { throw ProtocolError.system("Accepting the game connection", errno) }
            var timeout = timeval(tv_sec: 4, tv_usec: 0)
            let size = socklen_t(MemoryLayout<timeval>.size)
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, size)
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, size)
            var one: Int32 = 1
            let optionSize = socklen_t(MemoryLayout<Int32>.size)
            setsockopt(fd, Int32(IPPROTO_TCP), TCP_NODELAY, &one, optionSize)
            #if canImport(Darwin)
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, optionSize)
            #endif

            let connection = TASConnection(descriptor: fd, replyTimeout: replyTimeout)
            do {
                try connection.identify(token: token)
            } catch {
                // An unrelated client can reach loopback, but cannot control this session.
                continue
            }
            try connection.setReadTimeout(seconds: replyTimeout)
            return connection
        }
        throw ProtocolError.timeout
    }
}
