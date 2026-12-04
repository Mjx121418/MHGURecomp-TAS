import Foundation
import TASWire

/// Owns the local process. The SwiftUI views work entirely with decoded wire messages.
package final class LocalSession {
    package enum Event {
        case state(SessionState)
        case frame(PreviewFrame)
        case error(String)
        case exit(Int32?)
    }

    private let queue = DispatchQueue(label: "TASStudio.session")
    private var process: Process?
    private var connection: TASConnection?
    private var timer: DispatchSourceTimer?
    private var observer: ((Event) -> Void)?
    private var finishCallbacks: [() -> Void] = []
    private var lastFrame: UInt64 = 0

    package init() {}

    package func start(executable: URL, environment: [String: String] = ProcessInfo.processInfo.environment,
                       observer: @escaping (Event) -> Void) {
        queue.async { [self] in
            guard process == nil else { return }
            self.observer = observer
            do {
                let listener = try TASListener()
                let token = UUID().uuidString.replacingOccurrences(of: "-", with: "")
                let child = Process()
                child.executableURL = executable
                child.currentDirectoryURL = executable.deletingLastPathComponent()
                var environment = environment
                environment["MHGU_TAS_INTERACTIVE"] = "1"
                environment["MHGU_TAS_FRONTEND_PORT"] = String(listener.port)
                environment["MHGU_TAS_FRONTEND_HOST"] = "127.0.0.1"
                environment["MHGU_TAS_FRONTEND_TOKEN"] = token
                child.environment = environment
                child.terminationHandler = { [weak self] child in
                    guard let self else { return }
                    self.queue.async { self.didExit(child) }
                }
                try child.run()
                process = child
                let timeout = environment["MHGU_TAS_FRONTEND_CONNECT_TIMEOUT"].flatMap(Int.init) ?? 15
                connection = try listener.accept(token: token, timeout: min(max(timeout, 1), 300),
                                                 whileRunning: { child.isRunning })
                lastFrame = 0
                let timer = DispatchSource.makeTimerSource(queue: queue)
                timer.schedule(deadline: .now(), repeating: .milliseconds(25), leeway: .milliseconds(2))
                timer.setEventHandler { [weak self] in self?.poll() }
                self.timer = timer
                timer.resume()
            } catch {
                emit(.error(error.localizedDescription))
                if let process, process.isRunning { process.terminate() }
                else if process == nil { emit(.exit(nil)) }
            }
        }
    }

    package func send(_ command: @escaping (TASConnection) throws -> Void) {
        queue.async { [self] in
            guard let connection else { return }
            do { try command(connection) }
            catch { handle(error) }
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
                } else {
                    try connection.saveState(to: url)
                }
                let restored = state
                DispatchQueue.main.async { completion(.success(restored)) }
            } catch {
                handle(error)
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
            emit(.state(try connection.state()))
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
        stopPolling()
        process = nil
        connection = nil
        emit(.exit(child.terminationStatus))
        finish()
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
