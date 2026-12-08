import AppKit
import SwiftUI
import TASRuntime
import TASWire
import UniformTypeIdentifiers

struct LaunchOptions {
    enum Backend: String, CaseIterable { case native = "Native", nativeState = "Native Savestates", vm = "VM" }
    enum NativeAction: String, CaseIterable { case record = "New Recording", replay = "Replay Movie" }
    enum NativeStateAction: String, CaseIterable {
        case record = "New Recording", replay = "Replay Movie", restore = "Load State"
    }
    enum VMAction: String, CaseIterable { case record = "New Recording", restore = "Load Snapshot" }

    var backend = Backend.native
    var nativeAction = NativeAction.record
    var nativeStateAction = NativeStateAction.record
    var vmAction = VMAction.record
    var executable = LaunchOptions.existingPath("build/mhgurecomp")
    var stateExecutable = LaunchOptions.existingPath("build-native-graphics-state/mhgurecomp")
    var gameData = LaunchOptions.environmentPath("MHGU_GAME_DIR")
    var stateGameData = LaunchOptions.environmentPath("MHGU_GAME_DIR") ??
        LaunchOptions.existingPath("../MHGURecomp/build/data")
    var nativeState: URL?
    var nativeSave = LaunchOptions.environmentPath("MHGU_SAVE_DIR")
    var initialTime = ProcessInfo.processInfo.environment["MHGU_TAS_UNIX_EPOCH"] ?? "2000-01-01T00:00:00Z"
    var movie: URL?
    var replayFrames = ""
    var exportVideo = false
    var helper = LaunchOptions.existingPath("build/virtualization/mhgu-vz")
    var kernel = LaunchOptions.environmentPath("MHGU_TAS_VZ_KERNEL") ?? LaunchOptions.existingPath("../MHGURecomp/build/tas-vm/Image")
    var runtime = LaunchOptions.environmentPath("MHGU_TAS_VZ_RUNTIME") ?? LaunchOptions.existingPath("build/virtualization/runtime-270p-recording.img")
    var assets = LaunchOptions.environmentPath("MHGU_TAS_VZ_ASSETS") ?? LaunchOptions.existingPath("../MHGURecomp/build/tas-vm/full-game/assets.img")
    var vmSave = LaunchOptions.environmentPath("MHGU_TAS_VZ_SAVE_DIR")
    var snapshot = LaunchOptions.environmentPath("MHGU_TAS_VZ_LOAD")

    private static func existingPath(_ path: String) -> URL? {
        let url = URL(fileURLWithPath: path).standardizedFileURL
        return FileManager.default.fileExists(atPath: url.path) ? url : nil
    }

    private static func environmentPath(_ key: String) -> URL? {
        ProcessInfo.processInfo.environment[key].flatMap(existingPath)
    }
}

@MainActor
struct LauncherView: View {
    @ObservedObject var model: StudioModel
    @Binding var options: LaunchOptions
    private enum Selection { case file, directory, save }

    var body: some View {
        Form {
            Section {
                Picker("Mode", selection: $options.backend) {
                    ForEach(LaunchOptions.Backend.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                }
                .pickerStyle(.segmented)

                switch options.backend {
                case .native:
                    Picker("Session", selection: $options.nativeAction) {
                        ForEach(LaunchOptions.NativeAction.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }
                case .nativeState:
                    Picker("Session", selection: $options.nativeStateAction) {
                        ForEach(LaunchOptions.NativeStateAction.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }
                case .vm:
                    Picker("Session", selection: $options.vmAction) {
                        ForEach(LaunchOptions.VMAction.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }
                }
            } header: {
                Text("Launch TAS Session")
            }
            .disabled(model.exportingVideo)

            Section {
                switch options.backend {
                case .native:
                    path("Game Executable", $options.executable)
                    path("Game Data", $options.gameData, selection: .directory, fallback: "Next to the game executable")
                    if options.nativeAction == .replay {
                        path("Input Movie", $options.movie)
                        TextField(options.exportVideo ? "Replay Frames" : "Pause After Frames",
                                  text: $options.replayFrames, prompt: Text("End of movie"))
                            .accessibilityHint(options.exportVideo ? "Leave blank to export the entire movie." :
                                               "Enter 0 to pause before applying any recorded input.")
                        Toggle("Export MP4", isOn: $options.exportVideo)
                    }
                    nativeStartingOptions(replaying: options.nativeAction == .replay)
                case .nativeState:
                    path("Game Executable", $options.stateExecutable)
                        .help("Choose the Vulkan build compiled with TAS_CONTINUATIONS=1.")
                    path("Game Data", $options.stateGameData, selection: .directory, fallback: "Next to the game executable")
                    if options.nativeStateAction == .restore {
                        path("State Folder", $options.nativeState, selection: .directory)
                    } else {
                        if options.nativeStateAction == .replay {
                            path("Input Movie", $options.movie)
                            TextField("Pause After Frames", text: $options.replayFrames, prompt: Text("End of movie"))
                                .accessibilityHint("Enter 0 to pause before applying any recorded input.")
                        }
                        nativeStartingOptions(replaying: options.nativeStateAction == .replay)
                    }
                case .vm:
                    path("VM Launcher", $options.helper)
                    if options.vmAction == .record {
                        path("Linux Kernel", $options.kernel)
                        path("Runtime Image", $options.runtime)
                        path("Assets Image", $options.assets)
                        path("Starting Save", $options.vmSave, selection: .save, fallback: "Bundled or empty save")
                            .help("Choose the save folder or select its system file.")
                        initialTimeField
                    } else {
                        path("Snapshot", $options.snapshot, selection: .directory)
                    }
                }
            }
            .disabled(model.exportingVideo)

            if let message = model.message {
                Text(message).foregroundStyle(model.hasError ? Color.orange : Color.secondary)
                    .textSelection(.enabled)
            }

            HStack {
                Spacer()
                if model.exportingVideo {
                    ProgressView().controlSize(.small)
                    Button("Cancel Export") { model.stop() }
                } else {
                    Button(options.backend == .native && options.nativeAction == .replay && options.exportVideo ?
                           "Export Video" : "Launch", action: launch)
                        .buttonStyle(.borderedProminent)
                        .keyboardShortcut(.defaultAction)
                }
            }
        }
        .formStyle(.grouped)
        .frame(maxWidth: 700)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private func path(_ title: String, _ location: Binding<URL?>, selection: Selection = .file,
                      fallback: String? = nil) -> some View {
        LabeledContent(title) {
            HStack(spacing: 8) {
                Text(location.wrappedValue?.lastPathComponent ?? fallback ?? "Not selected")
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .foregroundStyle(.secondary)
                    .help(location.wrappedValue?.path ?? "")
                Button("Choose…") {
                    let panel = NSOpenPanel()
                    panel.title = title
                    panel.prompt = "Choose"
                    panel.canChooseDirectories = selection != .file
                    panel.canChooseFiles = selection != .directory
                    panel.directoryURL = location.wrappedValue?.deletingLastPathComponent()
                    if panel.runModal() == .OK { location.wrappedValue = panel.url }
                }
                .accessibilityLabel("Choose \(title)")
                if fallback != nil, location.wrappedValue != nil {
                    Button("Clear") { location.wrappedValue = nil }
                        .accessibilityLabel("Clear \(title)")
                }
            }
        }
    }

    private var initialTimeField: some View {
        TextField("Initial Time (UTC)", text: $options.initialTime, prompt: Text("2000-01-01T00:00:00Z"))
            .accessibilityHint("Enter a UTC date and time, such as 2000-01-01T00:00:00Z, or Unix seconds.")
    }

    @ViewBuilder
    private func nativeStartingOptions(replaying: Bool) -> some View {
        if replaying, let movie = options.movie, (try? InputMovie.hasStartingData(at: movie)) == true {
            LabeledContent("Starting Save and Time", value: "From movie")
        } else {
            path("Starting Save", $options.nativeSave, selection: .save, fallback: "Empty save")
                .help("Choose the save folder or select its system file.")
            initialTimeField
        }
    }

    private func initialEpoch() throws -> Int64 {
        let text = options.initialTime.trimmingCharacters(in: .whitespacesAndNewlines)
        let epoch = text.isEmpty ? MovieStart.defaultEpoch :
            Int64(text) ?? ISO8601DateFormatter().date(from: text).flatMap { Int64(exactly: $0.timeIntervalSince1970) }
        guard let epoch, (0...MovieStart.maxEpoch).contains(epoch) else {
            throw ProtocolError.invalidMessage("Enter an initial UTC time such as 2000-01-01T00:00:00Z or nonnegative Unix seconds.")
        }
        return epoch
    }

    private func launch() {
        do {
            var environment = ProcessInfo.processInfo.environment
            for key in ["MHGU_TAS_INPUT_SCRIPT", "MHGU_TAS_RECORD_INPUT", "MHGU_TAS_BOOT_CHECKPOINTS",
                        "MHGU_TAS_VIDEO", "MHGU_TAS_NATIVE_STATE", "MHGU_TAS_LOAD_STATE", "MHGU_TAS_SAVE_STATE",
                        "MHGU_TAS_SAVE_CHECKPOINT", "MHGU_TAS_FRAME_TRACE", "MHGU_TAS_UNIX_EPOCH",
                        "MHGU_TAS_VZ_UNIX_EPOCH"] {
                environment.removeValue(forKey: key)
            }
            switch options.backend {
            case .native, .nativeState:
                let states = options.backend == .nativeState
                let executable = try require(states ? options.stateExecutable : options.executable, "the game executable")
                environment["MHGU_GAME_DIR"] = (states ? options.stateGameData : options.gameData)?.path
                if states {
                    environment["MHGU_TAS_NATIVE_STATE"] = "1"
                    if options.nativeStateAction == .restore {
                        let slot = try NativeStateSlot(opening: require(options.nativeState, "a native state folder"))
                        model.launch(executable, environment: environment, nativeState: slot)
                        return
                    }
                }
                let replay = states ? options.nativeStateAction == .replay : options.nativeAction == .replay
                let inputMovie = replay ? try require(options.movie, "an input movie") : nil
                let embedded = try inputMovie.map(InputMovie.hasStartingData) ?? false
                if !embedded {
                    environment["MHGU_SAVE_DIR"] = try startingSave(options.nativeSave)
                    environment["MHGU_TAS_UNIX_EPOCH"] = String(try initialEpoch())
                }
                var video: VideoOutput?
                if let movie = inputMovie {
                    let count = try InputMovie.intervalCount(at: movie)
                    let text = options.replayFrames.trimmingCharacters(in: .whitespacesAndNewlines)
                    guard let frames = text.isEmpty ? count : UInt32(text), frames <= count else {
                        throw ProtocolError.invalidMessage("Choose a pause point from 0 to \(count) frames.")
                    }
                    environment["MHGU_TAS_INPUT_SCRIPT"] = movie.path
                    environment["MHGU_TAS_BOOT_CHECKPOINTS"] = String(UInt64(frames) + 1)
                    if !states && options.exportVideo {
                        guard frames > 0 else { throw ProtocolError.invalidMessage("Select at least one frame interval for video export.") }
                        guard let destination = chooseVideoOutput(for: movie) else { return }
                        guard !FileManager.default.fileExists(atPath: destination.path) else {
                            throw ProtocolError.invalidMessage("Choose a new filename for the video.")
                        }
                        video = try VideoOutput(destination: destination, environment: environment)
                    }
                }
                model.launch(executable, environment: environment, isolateSave: true, startReplay: replay, video: video)
            case .vm:
                let helper = try require(options.helper, "the signed VM launcher")
                if environment["MHGU_TAS_FRONTEND_CONNECT_TIMEOUT"] == nil {
                    environment["MHGU_TAS_FRONTEND_CONNECT_TIMEOUT"] = "120"
                }
                if options.vmAction == .restore {
                    let snapshot = try require(options.snapshot, "a snapshot folder")
                    let images = try SnapshotFiles.read(from: snapshot)
                    environment["MHGU_TAS_VZ_KERNEL"] = images.kernel.path
                    environment["MHGU_TAS_VZ_RUNTIME"] = images.runtime.path
                    environment["MHGU_TAS_VZ_ASSETS"] = images.assets.path
                    environment["MHGU_TAS_VZ_LOAD"] = snapshot.path
                    environment.removeValue(forKey: "MHGU_TAS_VZ_SAVE_DIR")
                } else {
                    environment["MHGU_TAS_VZ_KERNEL"] = try require(options.kernel, "the Linux kernel").path
                    environment["MHGU_TAS_VZ_RUNTIME"] = try require(options.runtime, "the VM runtime image").path
                    environment["MHGU_TAS_VZ_ASSETS"] = try require(options.assets, "the VM assets image").path
                    environment["MHGU_TAS_VZ_SAVE_DIR"] = try startingSave(options.vmSave)
                    let epoch = try initialEpoch()
                    if epoch != MovieStart.defaultEpoch { environment["MHGU_TAS_VZ_UNIX_EPOCH"] = String(epoch) }
                    environment.removeValue(forKey: "MHGU_TAS_VZ_LOAD")
                }
                model.launch(helper, environment: environment)
            }
        } catch {
            model.message = error.localizedDescription
            model.hasError = true
        }
    }

    private func chooseVideoOutput(for movie: URL) -> URL? {
        let panel = NSSavePanel()
        panel.title = "Export TAS Replay Video"
        panel.allowedContentTypes = [.mpeg4Movie]
        panel.nameFieldStringValue = movie.deletingPathExtension().lastPathComponent + ".mp4"
        panel.prompt = "Export"
        return panel.runModal() == .OK ? panel.url : nil
    }

    private func require(_ url: URL?, _ label: String) throws -> URL {
        guard let url, FileManager.default.fileExists(atPath: url.path) else {
            throw ProtocolError.invalidMessage("Choose \(label).")
        }
        return url
    }

    private func startingSave(_ directory: URL?) throws -> String? {
        guard var directory else { return nil }
        if ["system", "system_backup"].contains(directory.lastPathComponent) {
            directory.deleteLastPathComponent()
        }
        for file in ["save_0/system", "system"] {
            let system = directory.appendingPathComponent(file).resolvingSymlinksInPath()
            if (try? system.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true {
                return directory.path
            }
        }
        throw ProtocolError.invalidMessage("Choose the starting save folder or its system file.")
    }

    private struct SnapshotFiles: Decodable {
        struct Image: Decodable { let path: String }
        struct Images: Decodable { let kernel, runtime, assets: Image }
        let images: Images

        static func read(from directory: URL) throws -> Images {
            let manifest = directory.appendingPathComponent("slot.json")
            let file = try FileHandle(forReadingFrom: manifest)
            defer { try? file.close() }
            guard let bytes = try file.read(upToCount: 32 * 1024 + 1), bytes.count <= 32 * 1024 else {
                throw ProtocolError.invalidMessage("Invalid snapshot manifest.")
            }
            return try JSONDecoder().decode(Self.self, from: bytes).images
        }
    }
}
