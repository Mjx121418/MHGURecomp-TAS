import SwiftUI
import TASWire

@MainActor
struct StudioView: View {
    @ObservedObject var model: StudioModel
    @State private var launchOptions = LaunchOptions()

    var body: some View {
        if model.active && !model.exportingVideo {
            sessionView
        } else {
            LauncherView(model: model, options: $launchOptions)
        }
    }

    private var sessionView: some View {
        VStack(spacing: 0) {
            statusBar
            Divider()
            HSplitView {
                VStack(alignment: .leading, spacing: 18) {
                    preview
                        .padding(.top, 20)
                    ControllerView(model: model)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(.horizontal, 20)
                .frame(minWidth: 560, maxHeight: .infinity)
                InspectorView(state: model.session?.inspection, previous: model.previousInspection,
                              staged: model.session?.live == true ? model.input : nil)
                    .frame(minWidth: 260, idealWidth: 310, maxWidth: 420)
            }
        }
        .toolbar {
            ToolbarItemGroup(placement: .automatic) {
                Button { model.playPause() } label: {
                    let playing = model.session?.mode == .running || model.session?.mode == .stepping
                    Label(playing ? "Pause" : "Resume", systemImage: playing ? "pause.fill" : "play.fill")
                }
                .disabled(!canPlayPause)
                .help("Pause or resume (P)")

                HStack(spacing: 6) {
                    TextField("Frames", value: $model.frameCount, format: .number.grouping(.never))
                        .modifier(EndEditingOnSubmit())
                        .labelsHidden()
                        .multilineTextAlignment(.trailing)
                        .monospacedDigit()
                        .frame(width: 52)
                        .accessibilityLabel("Number of frames to step")
                        .help("Return applies the frame count. Escape leaves the field.")
                    Button { model.step(model.frameCount) } label: {
                        Label("Step", systemImage: "forward.frame")
                    }
                    .help("Advance the selected number of frames. N advances one frame.")
                }
                .disabled(model.transferringState || model.session?.canAdvance != true)

                if model.session?.supportsReplayRecording == true {
                    Button { model.recordFromHere() } label: {
                        Label("Record from Here", systemImage: "record.circle")
                    }
                    .disabled(model.transferringState || model.session?.canRecordFromHere != true)
                }

                if model.session?.supportsSavestates == true {
                    Button { model.saveState() } label: {
                        Label("Save State", systemImage: "square.and.arrow.down")
                    }
                    .disabled(!model.canUseSavestates)

                    Button { model.loadState() } label: {
                        Label("Load State", systemImage: "arrow.counterclockwise")
                    }
                    .disabled(!model.canUseSavestates)
                }

                Button { model.exportMovie() } label: {
                    Label("Export Movie", systemImage: "square.and.arrow.up")
                }
                .disabled(model.transferringState || model.session?.canExport != true || model.session?.mode != .paused ||
                          model.session?.pending == true)

                Button { model.stop() } label: { Label("End Session", systemImage: "stop") }
                    .disabled(!model.active || model.transferringState)
            }
        }
    }

    private var canPlayPause: Bool {
        guard !model.transferringState, let session = model.session, !session.pending else { return false }
        return session.canAdvance || session.mode == .running || session.mode == .stepping
    }

    private var statusBar: some View {
        HStack(spacing: 12) {
            HStack(spacing: 6) {
                Circle()
                    .fill(model.hasError ? Color.orange : model.active ? Color.accentColor : Color.secondary)
                    .frame(width: 7, height: 7)
                    .accessibilityHidden(true)
                Text(model.session?.mode.rawValue.capitalized ?? (model.active ? "Connecting" : "Disconnected"))
                    .fontWeight(.medium)
            }
            if let state = model.session {
                Divider().frame(height: 14)
                Text("Checkpoint \(state.checkpoint)")
                    .monospacedDigit()
                if let tick = state.inspection?.tick {
                    Text((Double(tick) / 19_200_000).formatted(.number.precision(.fractionLength(3))) + " s")
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                }
            }
            Spacer()
            if let message = model.message {
                Text(message)
                    .foregroundStyle(model.hasError ? Color.orange : Color.secondary)
                    .lineLimit(2)
                    .textSelection(.enabled)
            }
        }
        .font(.callout)
        .padding(.horizontal, 18)
        .padding(.vertical, 8)
    }

    private var preview: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Game Preview").font(.headline)
                Spacer()
                if model.previewNumber > 0 {
                    Text("Presented frame \(model.previewNumber)")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                }
            }
            Color.black
                .aspectRatio(16.0 / 9.0, contentMode: .fit)
                .overlay {
                    if let preview = model.preview {
                        Image(decorative: preview, scale: 1)
                            .resizable()
                            .scaledToFit()
                            .accessibilityLabel("Game preview")
                    } else {
                        VStack(spacing: 9) {
                            Image(systemName: "display").font(.system(size: 30))
                            Text(model.active ? "Advance the game to see its first frame." : "Open a game build to begin.")
                                .font(.callout)
                        }
                        .foregroundStyle(.white.opacity(0.7))
                    }
                }
                .clipShape(RoundedRectangle(cornerRadius: 8))
                .overlay {
                    RoundedRectangle(cornerRadius: 8).strokeBorder(.white.opacity(0.12))
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
        }
    }
}

struct EndEditingOnSubmit: ViewModifier {
    @FocusState private var editing: Bool

    func body(content: Content) -> some View {
        content
            .focused($editing)
            .onSubmit { editing = false }
    }
}
