import SwiftUI
import TASWire

struct InspectorView: View {
    let state: CheckpointState?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                HStack {
                    Text("Inspector").font(.headline)
                    Spacer()
                    if let state {
                        Text("#\(state.index)")
                            .font(.caption.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }

                if let state {
                    group("Quest") {
                        value("Town", number(state.town))
                        value("Number", number(state.questNumber))
                        value("Phase", number(state.questPhase))
                        value("Stage", number(state.questStage))
                    }

                    group("Random State") {
                        value("Game", hexWords(state.gameRng))
                        value("Global", hexWords(state.globalRng))
                    }

                    entities("Players", state.players)
                    entities("Monsters", state.enemies)
                } else {
                    Text("Checkpoint data will appear when the game starts.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
            }
            .padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(Color.secondary.opacity(0.05))
    }

    private func group<Content: View>(_ title: String, @ViewBuilder content: () -> Content) -> some View {
        GroupBox {
            VStack(alignment: .leading, spacing: 7, content: content)
                .padding(.top, 3)
        } label: {
            Text(title).font(.subheadline.weight(.semibold))
        }
    }

    private func entities(_ title: String, _ list: [CheckpointState.Entity?]?) -> some View {
        let present = (list ?? []).enumerated().compactMap { index, entity in
            entity.flatMap { $0.readable ? (index, $0) : nil }
        }
        return group(title) {
            if present.isEmpty {
                Text("No active entries").font(.caption).foregroundStyle(.secondary)
            }
            ForEach(present.indices, id: \.self) { index in
                let (slot, entity) = present[index]
                if index > 0 { Divider().padding(.vertical, 2) }
                Text("Slot \(slot + 1)").font(.caption.weight(.semibold))
                value("Position", position(entity.positionBits))
                value("Zone", number(entity.zone))
                value("Action", number(entity.action))
                if let hp = entity.hpBits { value("HP", number(hp)) }
            }
        }
    }

    private func value(_ title: String, _ text: String) -> some View {
        HStack(alignment: .top, spacing: 10) {
            Text(title).foregroundStyle(.secondary)
            Spacer(minLength: 0)
            Text(text).font(.caption.monospaced())
                .multilineTextAlignment(.trailing)
                .textSelection(.enabled)
        }
        .font(.callout)
    }

    private func number(_ n: UInt32?) -> String { n.map { $0.formatted() } ?? "—" }

    private func hexWords(_ words: [UInt32]?) -> String {
        words?.map { String(format: "%08X", $0) }.joined(separator: " ") ?? "—"
    }

    private func position(_ bits: [UInt32]?) -> String {
        bits?.map { Float(bitPattern: $0).formatted(.number.precision(.fractionLength(1))) }
            .joined(separator: ", ") ?? "—"
    }
}
