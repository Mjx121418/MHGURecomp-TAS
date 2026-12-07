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
                    path("Starting Save", $options.nativeSave, selection: .save, fallback: "Empty save")
                        .help("Choose the folder containing save_0 or select save_0/system.")
                    if options.nativeAction == .replay {
                        path("Input Movie", $options.movie)
                        TextField(options.exportVideo ? "Replay Frames" : "Pause After Frames",
                                  text: $options.replayFrames, prompt: Text("End of movie"))
                            .help(options.exportVideo ? "Leave blank to export the entire movie." :
                                  "Enter 0 to pause before applying any recorded input.")
                        Toggle("Export MP4", isOn: $options.exportVideo)
                    }
                case .nativeState:
                    path("Game Executable", $options.stateExecutable)
                        .help("Choose the Vulkan build compiled with TAS_CONTINUATIONS=1.")
                    path("Game Data", $options.stateGameData, selection: .directory, fallback: "Next to the game executable")
                    if options.nativeStateAction == .restore {
                        path("State Folder", $options.nativeState, selection: .directory)
                    } else {
                        path("Starting Save", $options.nativeSave, selection: .save, fallback: "Empty save")
                            .help("Choose the folder containing save_0 or select save_0/system.")
                        if options.nativeStateAction == .replay {
                            path("Input Movie", $options.movie)
                            TextField("Pause After Frames", text: $options.replayFrames, prompt: Text("End of movie"))
                                .help("Enter 0 to pause before applying any recorded input.")
                        }
                    }
                case .vm:
                    path("VM Launcher", $options.helper)
                    if options.vmAction == .record {
                        path("Linux Kernel", $options.kernel)
                        path("Runtime Image", $options.runtime)
                        path("Assets Image", $options.assets)
                        path("Starting Save", $options.vmSave, selection: .save, fallback: "Bundled or empty save")
                            .help("Choose the folder containing save_0 or select save_0/system.")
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

    private func launch() {
        do {
            var environment = ProcessInfo.processInfo.environment
            for key in ["MHGU_TAS_INPUT_SCRIPT", "MHGU_TAS_RECORD_INPUT", "MHGU_TAS_BOOT_CHECKPOINTS",
                        "MHGU_TAS_VIDEO", "MHGU_TAS_NATIVE_STATE", "MHGU_TAS_LOAD_STATE", "MHGU_TAS_SAVE_STATE",
                        "MHGU_TAS_SAVE_CHECKPOINT", "MHGU_TAS_FRAME_TRACE"] {
                environment.removeValue(forKey: key)
            }
            switch options.backend {
            case .native, .nativeState:
                let states = options.backend == .nativeState
                let executable = try require(states ? options.stateExecutable : options.executable, "the game executable")
                environment["MHGU_GAME_DIR"] = (states ? options.stateGameData : options.gameData)?.path
                if states {
                    environment["MHGU_TAS_NATIVE_STATE"] = "1"
                    environment["MHGU_NO_AUDIO"] = "1"
                    if options.nativeStateAction == .restore {
                        let slot = try NativeStateSlot(opening: require(options.nativeState, "a native state folder"))
                        model.launch(executable, environment: environment, nativeState: slot)
                        return
                    }
                }
                environment["MHGU_SAVE_DIR"] = try startingSave(options.nativeSave)
                let replay = states ? options.nativeStateAction == .replay : options.nativeAction == .replay
                var video: VideoOutput?
                if replay {
                    let movie = try require(options.movie, "an input movie")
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
        if directory.lastPathComponent == "system", directory.deletingLastPathComponent().lastPathComponent == "save_0" {
            directory.deleteLastPathComponent()
        }
        if directory.lastPathComponent == "save_0" { directory.deleteLastPathComponent() }
        let system = directory.appendingPathComponent("save_0/system")
        guard (try? system.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true else {
            throw ProtocolError.invalidMessage("Choose the starting save folder containing save_0/system.")
        }
        return directory.path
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
