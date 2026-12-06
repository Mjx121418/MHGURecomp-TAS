import SwiftUI
import TASWire

struct InspectorView: View {
    private typealias Actor = CheckpointState.Entity

    let state: CheckpointState?
    let previous: CheckpointState?
    let staged: ControllerInput?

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
                    if let previous {
                        Text("Changes since #\(previous.index)")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    inputGroup(state.appliedInput)

                    group("Quest") {
                        value("Town", number(state.town))
                        value("Number", number(state.questNumber))
                        value("Phase", number(state.questPhase))
                        value("Stage", number(state.questStage))
                    }

                    group("Random State") {
                        value("Game", hexWords(state.gameRng))
                        value("Global", hexWords(state.globalRng))
                        if let draws = state.rngDraws {
                            value("Game draws", drawCount(draws.game, before: previous?.rngDraws?.game))
                            value("Global draws", drawCount(draws.global, before: previous?.rngDraws?.global))
                        }
                    }

                    if let slot = state.localSlot, let hunter = actor(state.players, at: slot) {
                        group("Hunter") {
                            actorRows(hunter, before: actor(previous?.players, at: slot), slot: slot, monster: false)
                        }
                    }
                    entities(state.localSlot == nil ? "Players" : "Other players", state.players,
                             before: previous?.players, excluding: state.localSlot)
                    entities("Monsters", state.enemies, before: previous?.enemies, monster: true,
                             hunter: state.localSlot.flatMap { actor(state.players, at: $0) })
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

    private func inputGroup(_ applied: CheckpointState.AppliedInput?) -> some View {
        group("Input") {
            if let staged { value("Staged", packet(buttons: staged.buttons, sticks: staged.sticks)) }
            if let applied {
                value("Applied #\(applied.interval)", packet(buttons: applied.buttons, sticks: applied.sticks))
            } else {
                value("Applied", "—")
            }
        }
    }

    private func packet(buttons: UInt16, sticks: [Int16]) -> String {
        let labels = PadButton.allCases.filter { buttons & $0.bit != 0 }.map(\.label).joined(separator: " ")
        guard sticks.count == 4 else { return labels.isEmpty ? "—" : labels }
        return "\(labels.isEmpty ? "Neutral buttons" : labels)\nL (\(sticks[0]), \(sticks[1]))\nR (\(sticks[2]), \(sticks[3]))"
    }

    private func entities(_ title: String, _ list: [Actor?]?, before: [Actor?]?, excluding: Int? = nil,
                          monster: Bool = false, hunter: Actor? = nil) -> some View {
        let present: [(Int, Actor)] = (list ?? []).enumerated().compactMap { index, entity in
            guard index != excluding, let entity, entity.readable else { return nil }
            return (index, entity)
        }
        return group(title) {
            if present.isEmpty {
                Text("No active entries").font(.caption).foregroundStyle(.secondary)
            }
            ForEach(present.indices, id: \.self) { index in
                let (slot, entity) = present[index]
                if index > 0 { Divider().padding(.vertical, 2) }
                actorRows(entity, before: actor(before, at: slot), slot: slot, monster: monster, hunter: hunter)
            }
        }
    }

    private func actor(_ list: [Actor?]?, at slot: Int) -> Actor? {
        guard let list, list.indices.contains(slot), let actor = list[slot], actor.readable else { return nil }
        return actor
    }

    @ViewBuilder
    private func actorRows(_ entity: Actor, before: Actor?, slot: Int, monster: Bool, hunter: Actor? = nil) -> some View {
        let old = entity.lifetime != nil && entity.lifetime == before?.lifetime ? before : nil
        Text("Slot \(slot + 1)").font(.caption.weight(.semibold))
        if let id = entity.networkId { value("Network ID", number(id)) }
        value("Position", position(entity.positionBits))
        value("Zone", entity.zone == 255 ? "—" : number(entity.zone))
        let action = actionLabel(entity, monster: monster)
        if let old, let before = actionLabel(old, monster: monster), let action, before != action {
            value("Action", "\(before) → \(action)")
        } else {
            value("Action", action ?? "—")
        }
        if let hp = entity.hpBits {
            let max = entity.maxHp.map { " / \(number($0))" } ?? ""
            value("HP", "\(number(hp))\(max)\(delta(Int(hp), old?.hpBits.map(Int.init)))")
        }
        if monster {
            if let hunter, let distance = distanceXZ(entity, hunter) {
                value("Hunter distance XZ", distance.formatted(.number.precision(.fractionLength(2))))
            }
            if let parts = entity.parts?.filter({ $0.remaining != 0 || $0.cycles != 0 }), !parts.isEmpty {
                DisclosureGroup("Part flinch thresholds") {
                    ForEach(parts, id: \.slot) { part in
                        let previousPart = old?.parts?.first { $0.slot == part.slot }
                        let remaining = "\(part.remaining)\(delta(part.remaining, previousPart?.remaining))"
                        let cycles = "\(part.cycles)\(delta(part.cycles, previousPart?.cycles))"
                        value("Part \(part.slot)", "\(remaining) · Cycles \(cycles)")
                    }
                }
            }
        } else {
            if let old, let distance = distanceXZ(entity, old) {
                value("Moved XZ", distance.formatted(.number.precision(.fractionLength(2))))
            }
            if let rate = motionValue(entity.motionRateBits) { value("Animation rate", "\(rate)×") }
            if let attack = entity.meleeAttack { meleeAttack(attack) }
            if let table = entity.commandTable { commandTable(table) }
        }
    }

    @ViewBuilder
    private func meleeAttack(_ attack: Actor.MeleeAttack) -> some View {
        value("Melee attack", "#\(attack.number) · MV \(attack.motionValue)")
        if let opens = motionValue(attack.opensInBits), let active = motionValue(attack.activeTimeBits) {
            if opens > 0 {
                value("Hitbox", "Opens in \(opens) · Duration \(active)")
            } else if active > 0 {
                value("Hitbox", "Active · \(active) remaining")
            } else {
                value("Hitbox", "Window elapsed")
            }
        }
    }

    @ViewBuilder
    private func commandTable(_ table: Actor.CommandTable) -> some View {
        if table.active {
            DisclosureGroup("Command table #\(table.tableId)") {
                if let bits = table.frameStepBits, bits.count == 2,
                   let frame = motionValue(bits[0]), let step = motionValue(bits[1]) {
                    value("Frame / Step", "\(frame) / \(step)")
                }
                if let delay = motionValue(table.delayBits) { value("Delay", String(delay)) }
                if let count = table.entryCount { value("Entries", String(count)) }
                if let entries = table.matchedEntries {
                    value("Latched entries", entries.isEmpty ? "None" : entries.map(String.init).joined(separator: ", "))
                }
                if let timings = table.entryTimingBits {
                    ForEach(timings.indices, id: \.self) { index in
                        if let bits = timings[index], bits.count == 3,
                           let pre = motionValue(bits[0]), let start = motionValue(bits[1]), let end = motionValue(bits[2]) {
                            value("Entry \(index)", "PreFrame \(pre)\nStartFrame \(start)\nEndFrame \(end)")
                        } else {
                            value("Entry \(index)", "Timing unavailable")
                        }
                    }
                }
            }
        } else {
            value("Command table", "Inactive")
        }
    }

    private func actionLabel(_ actor: Actor, monster: Bool) -> String? {
        guard let action = actor.action else { return nil }
        if monster { return "\(action & 0xff):\((action >> 8) & 0xff)" }
        return actor.actionNo.map { "\(action):\($0)" } ?? String(action)
    }

    private func delta(_ value: Int, _ before: Int?) -> String {
        guard let before, before != value else { return "" }
        return value > before ? " (+\(value - before))" : " (−\(before - value))"
    }

    private func drawCount(_ value: UInt64, before: UInt64?) -> String {
        guard let before, value > before else { return value.formatted() }
        return "\(value.formatted()) (+\((value - before).formatted()))"
    }

    private func motionValue(_ bits: UInt32?) -> Float? {
        guard let bits else { return nil }
        let value = Float(bitPattern: bits)
        return value.isFinite ? value : nil
    }

    private func distanceXZ(_ a: Actor, _ b: Actor) -> Double? {
        guard let zone = a.zone, zone != 255, b.zone == zone,
              let p = a.positionBits, p.count == 3, let q = b.positionBits, q.count == 3,
              let px = motionValue(p[0]), let pz = motionValue(p[2]),
              let qx = motionValue(q[0]), let qz = motionValue(q[2]) else { return nil }
        return hypot(Double(px) - Double(qx), Double(pz) - Double(qz))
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
