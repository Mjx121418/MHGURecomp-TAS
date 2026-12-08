import Darwin
import Foundation
import Virtualization

private struct Image: Codable, Equatable {
    let path: String
    let size: UInt64
    let inode: UInt64
    let modified: Date

    var url: URL { URL(fileURLWithPath: path) }

    init(_ url: URL) throws {
        let file = url.resolvingSymlinksInPath()
        let attributes = try FileManager.default.attributesOfItem(atPath: file.path)
        guard attributes[.type] as? FileAttributeType == .typeRegular,
              let size = (attributes[.size] as? NSNumber)?.uint64Value, size > 0,
              let inode = (attributes[.systemFileNumber] as? NSNumber)?.uint64Value,
              let modified = attributes[.modificationDate] as? Date else {
            throw LauncherError("Expected a regular file at \(file.path).")
        }
        self.path = file.path
        self.size = size
        self.inode = inode
        self.modified = modified
    }
}

private struct Images: Codable, Equatable {
    let kernel: Image
    let runtime: Image
    let assets: Image

    init(environment: [String: String]) throws {
        func required(_ name: String) throws -> Image {
            guard let path = environment[name], !path.isEmpty else { throw LauncherError("Set \(name).") }
            return try Image(URL(fileURLWithPath: path))
        }
        kernel = try required("MHGU_TAS_VZ_KERNEL")
        runtime = try required("MHGU_TAS_VZ_RUNTIME")
        assets = try required("MHGU_TAS_VZ_ASSETS")
    }

    func verify() throws {
        for file in [kernel, runtime, assets] where try Image(file.url) != file {
            throw LauncherError("The VM image changed on disk: \(file.path)")
        }
    }
}

private struct Machine: Codable {
    let identifier: Data
    let cpus: Int
    let memory: UInt64
    // Older slots omit this field and keep their original Linux boot arguments.
    let disableShaderPrebuild: Bool?

    @MainActor
    init(environment: [String: String]) throws {
        let config = VZVirtualMachineConfiguration.self
        let defaultCPUs = max(config.minimumAllowedCPUCount, min(4, config.maximumAllowedCPUCount))
        let cpuText = environment["MHGU_TAS_VZ_CPUS"] ?? String(defaultCPUs)
        let memoryText = environment["MHGU_TAS_VZ_MEMORY_MB"] ?? "4096"
        guard let cpus = Int(cpuText), (config.minimumAllowedCPUCount...config.maximumAllowedCPUCount).contains(cpus),
              cpus <= 32 else { throw LauncherError("Invalid MHGU_TAS_VZ_CPUS for this Mac.") }
        guard let megabytes = UInt64(memoryText), megabytes <= config.maximumAllowedMemorySize >> 20,
              megabytes << 20 >= config.minimumAllowedMemorySize else {
            throw LauncherError("Invalid MHGU_TAS_VZ_MEMORY_MB for this Mac.")
        }
        self.identifier = VZGenericMachineIdentifier().dataRepresentation
        self.cpus = cpus
        self.memory = megabytes << 20
        self.disableShaderPrebuild = true
    }

    @MainActor
    func configuration(images: Images) throws -> VZVirtualMachineConfiguration {
        guard (1...32).contains(cpus), let identifier = VZGenericMachineIdentifier(dataRepresentation: identifier) else {
            throw LauncherError("Invalid saved VM CPU count or machine identifier.")
        }
        let boot = VZLinuxBootLoader(kernelURL: images.kernel.url)
        boot.commandLine = "root=/dev/vda rootfstype=ext4 rootwait ro init=/sbin/init console=hvc0 LP_NUM_THREADS=\(cpus)"
        if disableShaderPrebuild == true { boot.commandLine += " MHGU_NO_PREBUILD=1" }
        let platform = VZGenericPlatformConfiguration()
        platform.machineIdentifier = identifier
        let console = VZVirtioConsoleDeviceSerialPortConfiguration()
        console.attachment = VZFileHandleSerialPortAttachment(fileHandleForReading: nil, fileHandleForWriting: .standardError)
        let config = VZVirtualMachineConfiguration()
        config.bootLoader = boot
        config.platform = platform
        config.cpuCount = cpus
        config.memorySize = memory
        config.serialPorts = [console]
        config.socketDevices = [VZVirtioSocketDeviceConfiguration()]
        config.storageDevices = try [images.runtime, images.assets].map { image in
            VZVirtioBlockDeviceConfiguration(attachment: try VZDiskImageStorageDeviceAttachment(url: image.url, readOnly: true))
        }
        try config.validate()
        try config.validateSaveRestoreSupport()
        return config
    }
}

private struct Slot: Codable {
    static let manifest = "slot.json"
    static let snapshot = "machine.vzvmsave"

    let version: Int
    let machine: Machine
    let images: Images
    let checkpoint: Data
    let snapshotSize: UInt64

    static func read(from directory: URL, images: Images) throws -> Slot {
        let manifest = directory.appendingPathComponent(Self.manifest)
        guard try Image(manifest).size <= 32 * 1024 else { throw LauncherError("Savestate manifest is too large.") }
        let slot = try JSONDecoder().decode(Self.self, from: Data(contentsOf: manifest))
        guard slot.version == 1 else { throw LauncherError("Unsupported savestate version.") }
        guard slot.images == images else { throw LauncherError("This savestate requires the original kernel and VM disk images.") }
        let snapshot = try Image(directory.appendingPathComponent(Self.snapshot))
        guard snapshot.size == slot.snapshotSize else { throw LauncherError("The savestate file is incomplete or has changed.") }
        return slot
    }
}

private struct GuestStatus: Decodable {
    let mode: String
    let pending: Bool
}

@MainActor
private final class ConnectionAttempt {
    var pending: CheckedContinuation<VZVirtioSocketConnection, Error>?

    init(_ pending: CheckedContinuation<VZVirtioSocketConnection, Error>) { self.pending = pending }

    func finish(_ result: Result<VZVirtioSocketConnection, Error>) {
        guard let pending else {
            if case let .success(late) = result { late.close() }
            return
        }
        self.pending = nil
        pending.resume(with: result)
    }
}

@MainActor
private final class Guest {
    let vm: VZVirtualMachine
    let machine: Machine

    init(machine: Machine, images: Images) throws {
        self.machine = machine
        vm = VZVirtualMachine(configuration: try machine.configuration(images: images))
    }

    private func connect() async throws -> VZVirtioSocketConnection {
        guard let socket = vm.socketDevices.first as? VZVirtioSocketDevice else {
            throw LauncherError("The VM is missing its virtio socket.")
        }
        return try await withCheckedThrowingContinuation { continuation in
            let attempt = ConnectionAttempt(continuation)
            DispatchQueue.main.asyncAfter(deadline: .now() + .seconds(2)) {
                attempt.finish(.failure(LauncherError("Timed out connecting to the TAS guest.")))
            }
            socket.connect(toPort: 4053) { attempt.finish($0) }
        }
    }

    func exchange(_ request: Packet) async throws -> Packet {
        try await exchange(request, over: connect())
    }

    private func exchange(_ request: Packet, over connection: VZVirtioSocketConnection) async throws -> Packet {
        defer { connection.close() }
        let fd = connection.fileDescriptor
        return try await Task.detached {
            let timeoutMS: Int32 = request.kind == Packet.snapshotReady ? 90_000 : 10_000
            try SocketIO.configure(fd, timeout: 10)
            try request.write(to: fd)
            guard let reply = try Packet.read(from: fd, limit: 64 << 20, timeoutMS: timeoutMS) else {
                throw LauncherError("The TAS guest disconnected before replying.")
            }
            // EOF confirms the guest closed this request before taking a machine snapshot.
            guard try SocketIO.read(fd, count: 1, allowEOF: true, timeoutMS: timeoutMS) == nil else {
                throw LauncherError("Unexpected data after the TAS guest reply.")
            }
            return reply
        }.value
    }

    func waitForListener(startingSave: Packet? = nil, startingEpoch: Packet? = nil) async throws {
        let clock = ContinuousClock()
        let deadline = clock.now.advanced(by: .seconds(90))
        var epoch = startingEpoch
        while true {
            var connected = false
            do {
                let connection = try await connect()
                connected = true
                if let request = epoch {
                    let reply = try await exchange(request, over: connection)
                    if reply.kind == Packet.errorReply {
                        let message = String(decoding: reply.body, as: UTF8.self)
                        if message.hasPrefix("The first guest request") {
                            throw LauncherError("Rebuild the VM runtime image to select the initial time.")
                        }
                        throw LauncherError(message)
                    }
                    guard reply.kind == Packet.ok.kind, reply.body.isEmpty else {
                        throw LauncherError("Unexpected reply to the initial time.")
                    }
                    epoch = nil
                    continue
                }
                let reply = try await exchange(startingSave ?? Packet(Packet.status), over: connection)
                if reply.kind == Packet.errorReply { throw LauncherError(String(decoding: reply.body, as: UTF8.self)) }
                let expected = startingSave == nil ? Packet.stateReply : Packet.ok.kind
                guard reply.kind == expected else { throw LauncherError("Unexpected TAS guest startup reply.") }
                return
            } catch {
                if connected, startingSave != nil || epoch != nil {
                    throw LauncherError("VM startup options failed. \(error.localizedDescription)")
                }
                guard vm.state == .running, clock.now < deadline else { throw error }
                try await Task.sleep(nanoseconds: 200_000_000)
            }
        }
    }

    func snapshotCheckpoint() async throws -> Data {
        let reply = try await exchange(Packet(Packet.snapshotReady))
        if reply.kind == Packet.errorReply { throw LauncherError(String(decoding: reply.body, as: UTF8.self)) }
        guard reply.kind == Packet.stateReply else { throw LauncherError("Invalid guest checkpoint reply.") }
        return reply.body
    }

    func pausedCheckpoint() async throws -> Data {
        let reply = try await exchange(Packet(Packet.status))
        guard reply.kind == Packet.stateReply else { throw LauncherError("Invalid TAS guest status.") }
        let status = try JSONDecoder().decode(GuestStatus.self, from: reply.body)
        guard status.mode == "paused", !status.pending else {
            throw LauncherError("Pause the game at a checkpoint before loading.")
        }
        return reply.body
    }

    func stop() async throws {
        if vm.canStop { try await vm.stop() }
    }
}

@MainActor
private final class Session {
    private var guest: Guest
    private let images: Images

    init(guest: Guest, images: Images) { self.guest = guest; self.images = images }

    static func restore(from directory: URL, images: Images) async throws -> Guest {
        try images.verify()
        let slot = try Slot.read(from: directory, images: images)
        let guest = try Guest(machine: slot.machine, images: images)
        do {
            try await guest.vm.restoreMachineStateFrom(url: directory.appendingPathComponent(Slot.snapshot))
            try await guest.vm.resume()
            try await guest.waitForListener()
            let restored = try await guest.pausedCheckpoint()
            guard restored == slot.checkpoint else { throw LauncherError("The restored checkpoint differs from the saved checkpoint.") }
            try images.verify()
            return guest
        } catch {
            try? await guest.stop()
            throw error
        }
    }

    private func save(to directory: URL) async throws {
        let fm = FileManager.default
        guard !fm.fileExists(atPath: directory.path) else { throw LauncherError("Choose an unused savestate name.") }
        let checkpoint = try await guest.snapshotCheckpoint()
        try images.verify()
        let temporary = directory.deletingLastPathComponent().appendingPathComponent(".mhgu-state-\(UUID())", isDirectory: true)
        try fm.createDirectory(at: temporary, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: temporary) }
        let snapshot = temporary.appendingPathComponent(Slot.snapshot)
        try await guest.vm.pause()
        do {
            try await guest.vm.saveMachineStateTo(url: snapshot)
        } catch {
            try await guest.vm.resume()
            throw error
        }
        try await guest.vm.resume()
        try images.verify()
        let slot = Slot(version: 1, machine: guest.machine, images: images, checkpoint: checkpoint,
                        snapshotSize: try Image(snapshot).size)
        try JSONEncoder().encode(slot).write(to: temporary.appendingPathComponent(Slot.manifest), options: .atomic)
        let renamed = temporary.path.withCString { source in
            directory.path.withCString { destination in
                renamex_np(source, destination, UInt32(RENAME_EXCL))
            }
        }
        guard renamed == 0 else { throw LauncherError.system("Publishing the savestate directory") }
    }

    private func transferState(_ request: Packet) async throws {
        guard let path = String(data: request.body, encoding: .utf8), path.hasPrefix("/"), !path.contains("\0") else {
            throw LauncherError("Expected an absolute local savestate directory.")
        }
        let directory = URL(fileURLWithPath: path, isDirectory: true)
        if request.kind == Packet.save {
            try await save(to: directory)
        } else {
            _ = try await guest.pausedCheckpoint()
            // Keep the current paused VM available if validation or restore fails.
            let replacement = try await Self.restore(from: directory, images: images)
            do { try await guest.stop() } catch {
                try? await replacement.stop()
                throw error
            }
            guest = replacement
        }
    }

    func serve(frontend fd: Int32) async throws {
        while let request = try await Task.detached(operation: { try Packet.read(from: fd, limit: 4096) }).value {
            let reply: Packet
            switch request.kind {
            case Packet.save, Packet.load:
                do {
                    try await transferState(request)
                    reply = .ok
                } catch {
                    guard guest.vm.state == .running else { throw error }
                    reply = .error(error)
                }
            case 1...Packet.stop, Packet.movieStart, Packet.keyboard:
                reply = try await guest.exchange(request)
            default:
                reply = .error(LauncherError("Unknown TAS frontend command."))
            }
            try await Task.detached { try reply.write(to: fd) }.value
            if request.kind == Packet.stop && reply.kind == Packet.ok.kind { return }
        }
    }

    func stop() async { try? await guest.stop() }
}

@main
struct VMHost {
    @MainActor
    static func main() async {
        do {
            let environment = ProcessInfo.processInfo.environment
            guard let text = environment["MHGU_TAS_FRONTEND_PORT"], let port = UInt16(text), port != 0,
                  let token = environment["MHGU_TAS_FRONTEND_TOKEN"], token.utf8.count == 32 else {
                throw LauncherError("Launch the VM from TAS Studio or the savestate verifier.")
            }
            let images = try Images(environment: environment)
            let guest: Guest
            if let path = environment["MHGU_TAS_VZ_LOAD"] {
                guest = try await Session.restore(from: URL(fileURLWithPath: path, isDirectory: true), images: images)
            } else {
                let startingSave = try environment["MHGU_TAS_VZ_SAVE_DIR"].map { try Packet.startingSave(in: $0) }
                let startingEpoch = try environment["MHGU_TAS_VZ_UNIX_EPOCH"].map(Packet.setStartingEpoch)
                guest = try Guest(machine: Machine(environment: environment), images: images)
                do {
                    try await guest.vm.start()
                    try await guest.waitForListener(startingSave: startingSave, startingEpoch: startingEpoch)
                } catch {
                    try? await guest.stop()
                    throw error
                }
            }
            let session = Session(guest: guest, images: images)
            do {
                let fd = try SocketIO.connectToFrontend(port: port)
                defer { close(fd) }
                try SocketIO.write(fd, Data("MHGUTAS1-UI\(token)".utf8))
                try await session.serve(frontend: fd)
            } catch {
                await session.stop()
                throw error
            }
            await session.stop()
        } catch {
            fputs("\(error.localizedDescription)\n", stderr)
            exit(EXIT_FAILURE)
        }
    }
}
