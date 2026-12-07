import Foundation
import TASWire

/// Owns the local process. The SwiftUI views work entirely with decoded wire messages.
package final class LocalSession {
    package enum Event {
        case state(SessionState)
        case frame(PreviewFrame)
        case error(String)
        case video(URL)
        case exit(Int32?)
    }

    private let queue = DispatchQueue(label: "TASStudio.session")
    private var process: Process?
    private var connection: TASConnection?
    private var timer: DispatchSourceTimer?
    private var observer: ((Event) -> Void)?
    private var finishCallbacks: [() -> Void] = []
    private var lastFrame: UInt64 = 0
    private var pollStateNext = true
    private var workingSaveDirectory: URL?
    private var movieStart: MovieStart?
    private var startReplay = false
    private var nativeSavestates = false
    private var pendingVideo: PendingVideo?
    private var videoCancelled = false

    package init() {}

    package func start(executable: URL, environment: [String: String] = ProcessInfo.processInfo.environment,
                       isolateSave: Bool = false, startReplay: Bool = false, video: VideoOutput? = nil,
                       nativeState: NativeStateSlot? = nil,
                       observer: @escaping (Event) -> Void) {
        queue.async { [self] in
            guard process == nil else { return }
            self.observer = observer
            do {
                let child = Process()
                child.executableURL = executable
                child.currentDirectoryURL = executable.deletingLastPathComponent()
                var environment = environment
                nativeSavestates = environment["MHGU_TAS_NATIVE_STATE"] == "1"
                if isolateSave || nativeState != nil {
                    let files = FileManager.default
                    let work = files.temporaryDirectory.appendingPathComponent("MHGUTAS-\(UUID())", isDirectory: true)
                    try files.createDirectory(at: work, withIntermediateDirectories: false,
                                              attributes: [.posixPermissions: 0o700])
                    workingSaveDirectory = work
                    let save = work.appendingPathComponent("save", isDirectory: true)
                    if let nativeState {
                        try files.copyItem(at: nativeState.save, to: save)
                        movieStart = nativeState.movieStart
                        environment["MHGU_TAS_LOAD_STATE"] = nativeState.checkpoint.path
                        environment.removeValue(forKey: "MHGU_TAS_INPUT_SCRIPT")
                        environment.removeValue(forKey: "MHGU_TAS_BOOT_CHECKPOINTS")
                        environment.removeValue(forKey: "MHGU_TAS_REPLAY_TRACE")
                    } else {
                        var embedded: MovieStart?
                        if let sourceMovie = environment["MHGU_TAS_INPUT_SCRIPT"] {
                            let replay = try InputMovie.prepareReplay(at: URL(fileURLWithPath: sourceMovie), in: work)
                            environment["MHGU_TAS_INPUT_SCRIPT"] = replay.input.path
                            embedded = replay.start
                        }
                        let start: MovieStart
                        if let embedded { start = embedded }
                        else {
                            let epoch: Int64
                            if let value = environment["MHGU_TAS_UNIX_EPOCH"] {
                                guard let seconds = Int64(value) else {
                                    throw ProtocolError.invalidMessage("Invalid initial TAS system time.")
                                }
                                epoch = seconds
                            } else { epoch = MovieStart.defaultEpoch }
                            let source = environment["MHGU_SAVE_DIR"].map { URL(fileURLWithPath: $0, isDirectory: true) }
                            start = try MovieStart(epoch: epoch, saveRoot: source)
                        }
                        try start.writeSave(to: save)
                        movieStart = start
                    }
                    if let movieStart { environment["MHGU_TAS_UNIX_EPOCH"] = String(movieStart.epoch) }
                    environment["MHGU_SAVE_DIR"] = save.path
                }
                child.terminationHandler = { [weak self] child in
                    guard let self else { return }
                    self.queue.async { self.didExit(child) }
                }
                if let video {
                    try startVideo(video, child: child, environment: environment)
                    return
                }
                let listener = try TASListener()
                let token = UUID().uuidString.replacingOccurrences(of: "-", with: "")
                environment["MHGU_TAS_INTERACTIVE"] = "1"
                environment["MHGU_TAS_FRONTEND_PORT"] = String(listener.port)
                environment["MHGU_TAS_FRONTEND_HOST"] = "127.0.0.1"
                environment["MHGU_TAS_FRONTEND_TOKEN"] = token
                child.environment = environment
                try child.run()
                process = child
                let timeout = environment["MHGU_TAS_FRONTEND_CONNECT_TIMEOUT"].flatMap(Int.init) ?? 15
                connection = try listener.accept(token: token, timeout: min(max(timeout, 1), 300),
                                                 whileRunning: { child.isRunning })
                lastFrame = 0
                pollStateNext = true
                self.startReplay = startReplay
                let timer = DispatchSource.makeTimerSource(queue: queue)
                timer.schedule(deadline: .now(), repeating: .nanoseconds(1_000_000_000 / 60), leeway: .milliseconds(1))
                timer.setEventHandler { [weak self] in self?.poll() }
                self.timer = timer
                timer.resume()
            } catch {
                emit(.error(error.localizedDescription))
                if let process, process.isRunning { process.terminate() }
                else if process == nil {
                    removeWorkingSave()
                    emit(.exit(nil))
                }
            }
        }
    }

    private func startVideo(_ output: VideoOutput, child: Process, environment: [String: String]) throws {
        let pipe = Pipe()
        let video = try PendingVideo(output: output, pipe: pipe)
        var environment = environment
        for key in ["MHGU_TAS_INTERACTIVE", "MHGU_TAS_VM_VSOCK", "MHGU_TAS_FRONTEND_PORT"] {
            environment.removeValue(forKey: key)
        }
        environment["MHGU_TAS_VIDEO"] = "1"
        child.environment = environment
        child.standardOutput = pipe
        video.encoder.terminationHandler = { [weak self] encoder in
            guard let self else { return }
            self.queue.async {
                guard self.pendingVideo?.encoder === encoder else { return }
                if encoder.terminationStatus != 0, let game = self.process, game.isRunning { game.terminate() }
                self.finishVideoIfExited()
            }
        }
        do {
            try Data().write(to: video.encoderLog)
            let log = try FileHandle(forWritingTo: video.encoderLog)
            defer { try? log.close() }
            video.encoder.standardError = log
            try video.encoder.run()
            try child.run()
            process = child
            pendingVideo = video
            videoCancelled = false
        } catch {
            try? pipe.fileHandleForWriting.close()
            if video.encoder.isRunning { video.encoder.terminate() }
            try? FileManager.default.removeItem(at: video.work)
            throw error
        }
    }

    package func send(_ command: @escaping (TASConnection) throws -> Void) {
        queue.async { [self] in
            guard let connection else { return }
            do { try command(connection) }
            catch { handle(error) }
        }
    }

    package func exportMovie(to url: URL, completion: @escaping (Bool) -> Void) {
        queue.async { [self] in
            guard let connection else { return }
            do {
                let input = try connection.exportMovie()
                let start = try movieStart ?? connection.movieStart()
                let movie = try start.map { try InputMovie.wrap(input, start: $0) } ?? input
                try movie.write(to: url, options: .atomic)
                DispatchQueue.main.async { completion(start != nil) }
            } catch {
                emit(.error(error.localizedDescription))
            }
        }
    }

    package func transferState(at url: URL, loading: Bool,
                               completion: @escaping (Result<SessionState?, Error>) -> Void) {
        queue.async { [self] in
            do {
                guard let connection else { throw ProtocolError.disconnected }
                var state: SessionState?
                if loading {
                    try connection.loadState(from: url)
                    lastFrame = 0
                    state = try connection.state()
                } else if nativeSavestates {
                    guard let workingSaveDirectory else {
                        throw ProtocolError.invalidMessage("Native states require an isolated working save.")
                    }
                    let save = workingSaveDirectory.appendingPathComponent("save", isDirectory: true)
                    try NativeStateSlot.write(to: url, from: save, movieStart: movieStart, connection: connection)
                } else {
                    try connection.saveState(to: url)
                }
                let restored = state
                DispatchQueue.main.async { completion(.success(restored)) }
            } catch {
                if nativeSavestates, let protocolError = error as? ProtocolError, case .invalidMessage = protocolError {
                    emit(.error(error.localizedDescription))
                } else if nativeSavestates && !(error is ProtocolError) {
                    emit(.error(error.localizedDescription))
                } else {
                    handle(error)
                }
                DispatchQueue.main.async { completion(.failure(error)) }
            }
        }
    }

    package func stop(completion: (() -> Void)? = nil) {
        queue.async { [self] in
            if let completion { finishCallbacks.append(completion) }
            guard let process else {
                finish()
                return
            }
            if let video = pendingVideo {
                videoCancelled = true
                if process.isRunning { process.terminate() }
                if video.encoder.isRunning { video.encoder.terminate() }
                finishVideoIfExited()
                return
            }
            stopPolling()
            try? connection?.stop()
            connection = nil
            queue.asyncAfter(deadline: .now() + .seconds(5)) { [weak self, weak process] in
                guard let self, let process, self.process === process, process.isRunning else { return }
                process.terminate()
            }
        }
    }

    private func poll() {
        guard let connection else { return }
        do {
            // The inspector can use every other poll. Fetch the preview on each tick.
            if pollStateNext {
                let state = try connection.state()
                if nativeSavestates && state.supportsSavestates != true {
                    throw ProtocolError.invalidMessage("Rebuild the game with TAS_CONTINUATIONS=1 to use Native Savestates.")
                }
                if startReplay && state.mode == .paused {
                    startReplay = false
                    if state.canAdvance { try connection.resume() }
                }
                emit(.state(state))
            }
            pollStateNext.toggle()
            if let frame = try connection.frame(after: lastFrame) {
                lastFrame = frame.number
                emit(.frame(frame))
            }
        } catch { handle(error) }
    }

    private func handle(_ error: Error) {
        emit(.error(error.localizedDescription))
        if let error = error as? ProtocolError, case .rejected = error { return }
        stopPolling()
        // EOF requests a clean stop in the runtime.
        connection = nil
    }

    private func stopPolling() {
        timer?.cancel()
        timer = nil
    }

    private func didExit(_ child: Process) {
        guard process === child else { return }
        if pendingVideo != nil {
            finishVideoIfExited()
            return
        }
        stopPolling()
        process = nil
        connection = nil
        removeWorkingSave()
        emit(.exit(child.terminationStatus))
        finish()
    }

    private func finishVideoIfExited() {
        guard let video = pendingVideo, let game = process, !game.isRunning, !video.encoder.isRunning else { return }
        let files = FileManager.default
        if !videoCancelled {
            do {
                guard game.terminationStatus == 0, video.encoder.terminationStatus == 0 else {
                    throw ProtocolError.invalidMessage(video.failureMessage(gameStatus: game.terminationStatus))
                }
                let bytes = try video.pending.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
                guard bytes > 0 else { throw ProtocolError.invalidMessage("The export produced no video.") }
                try files.linkItem(at: video.pending, to: video.output.destination)
                emit(.video(video.output.destination))
            } catch { handle(error) }
        }
        try? files.removeItem(at: video.work)
        pendingVideo = nil
        process = nil
        removeWorkingSave()
        emit(.exit(nil))
        finish()
    }

    private func removeWorkingSave() {
        movieStart = nil
        if let workingSaveDirectory {
            try? FileManager.default.removeItem(at: workingSaveDirectory)
            self.workingSaveDirectory = nil
        }
    }

    private func finish() {
        let callbacks = finishCallbacks
        finishCallbacks.removeAll()
        DispatchQueue.main.async { for callback in callbacks { callback() } }
    }

    private func emit(_ event: Event) {
        guard let observer else { return }
        DispatchQueue.main.async { observer(event) }
    }
}
