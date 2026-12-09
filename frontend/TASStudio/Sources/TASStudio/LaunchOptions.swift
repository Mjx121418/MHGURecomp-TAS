import Foundation

struct LaunchOptions {
    enum Backend: String, CaseIterable { case native = "Native", nativeState = "Native Savestates" }
    enum NativeAction: String, CaseIterable { case record = "New Recording", replay = "Replay Movie" }
    enum NativeStateAction: String, CaseIterable {
        case record = "New Recording", replay = "Replay Movie", restore = "Load State"
    }
    enum PathKey: String { case executable, stateExecutable, gameData, stateGameData }

    var backend = Backend.native
    var nativeAction = NativeAction.record
    var nativeStateAction = NativeStateAction.record
    var executable: URL?
    var stateExecutable: URL?
    var gameData: URL?
    var stateGameData: URL?
    var nativeState: URL?
    var nativeSave = LaunchOptions.environmentPath("MHGU_SAVE_DIR")
    var initialTime = ProcessInfo.processInfo.environment["MHGU_TAS_UNIX_EPOCH"] ?? "2000-01-01T00:00:00Z"
    var movie: URL?
    var replayFrames = ""
    var exportVideo = false
    private(set) var pathConfigError: String?
    private var savedPaths: [String: String] = [:]

    private static let configURL: URL? = {
        let bundle = Bundle.main.bundleURL
        let frontend = bundle.pathExtension == "app" ? bundle : Bundle.main.executableURL
        return frontend?.resolvingSymlinksInPath().deletingLastPathComponent().appendingPathComponent("TASStudio.json")
    }()

    init() {
        if let config = Self.configURL {
            do {
                savedPaths = try JSONDecoder().decode([String: String].self, from: Data(contentsOf: config))
            } catch let error as CocoaError where error.code == .fileReadNoSuchFile {
                // The paths are initially unset.
            } catch {
                pathConfigError = "Could not read \(config.path). \(error.localizedDescription)"
            }
        } else {
            pathConfigError = "Could not find the TASStudio directory."
        }
        let gameOverride = Self.environmentPath("MHGU_GAME_DIR")
        executable = rememberedPath(.executable)
        stateExecutable = rememberedPath(.stateExecutable)
        gameData = gameOverride ?? rememberedPath(.gameData)
        stateGameData = gameOverride ?? rememberedPath(.stateGameData)
    }

    mutating func rememberPath(_ url: URL?, for key: PathKey) {
        savedPaths[key.rawValue] = url?.path
        guard let config = Self.configURL else { return }
        do {
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
            try encoder.encode(savedPaths).write(to: config, options: .atomic)
            pathConfigError = nil
        } catch {
            pathConfigError = "Could not save \(config.path). \(error.localizedDescription)"
        }
    }

    private func rememberedPath(_ key: PathKey) -> URL? {
        guard let path = savedPaths[key.rawValue], !path.isEmpty else { return nil }
        return URL(fileURLWithPath: path).standardizedFileURL
    }

    private static func environmentPath(_ key: String) -> URL? {
        guard let path = ProcessInfo.processInfo.environment[key], !path.isEmpty else { return nil }
        let url = URL(fileURLWithPath: path).standardizedFileURL
        return FileManager.default.fileExists(atPath: url.path) ? url : nil
    }
}
