import Foundation
import SwiftUI
import TASWire

private typealias Presentation = InspectorTree.Presentation

private struct InspectorLine: Identifiable {
    let id: String
    let label: String
    var value = ""
    var children: [InspectorLine] = []
    var disclosure = false
    var open = true
}

struct InspectorTreeView: View {
    let schema: InspectorTree
    let sample: InspectorSample
    let prior: InspectorSample

    var body: some View {
        let root = InspectorNode(type: schema.root, value: sample, prior: prior, id: "guest")
        ForEach(InspectorPresentation(schema: schema, rootSample: sample).lines(root)) { line in
            InspectorLineView(line: line)
        }
    }
}

private struct InspectorLineView: View {
    let line: InspectorLine
    @State private var expanded: Bool

    init(line: InspectorLine) {
        self.line = line
        _expanded = State(initialValue: line.open)
    }

    var body: some View {
        if line.disclosure {
            DisclosureGroup(isExpanded: $expanded) {
                VStack(alignment: .leading, spacing: 7) {
                    ForEach(line.children) { child in AnyView(InspectorLineView(line: child)) }
                }
                .padding(.top, 4)
            } label: {
                Text(line.label).font(.subheadline.weight(.semibold))
            }
        } else if line.value.isEmpty {
            Text(line.label).font(.caption.weight(.semibold))
        } else if line.label.isEmpty {
            Text(line.value).font(.callout.monospaced())
        } else {
            HStack(alignment: .top, spacing: 10) {
                Text(line.label).foregroundStyle(.secondary)
                Spacer(minLength: 0)
                Text(line.value)
                    .font(.caption.monospaced())
                    .multilineTextAlignment(.trailing)
                    .textSelection(.enabled)
            }
            .font(.callout)
        }
    }
}

private struct InspectorNode {
    let type: Int
    let value, prior: InspectorSample
    let id: String
    var hint: Presentation? = nil
    var index: Int? = nil
    var actor: String? = nil
}

private struct InspectorPresentation {
    let schema: InspectorTree
    let rootSample: InspectorSample

    private func presentation(_ definition: InspectorTree.NodeType, _ hint: Presentation?) -> Presentation {
        var style = definition.view ?? Presentation()
        guard let hint else { return style }
        style.label = hint.label ?? style.label
        style.layout = hint.layout ?? style.layout
        style.separator = hint.separator ?? style.separator
        style.prefix = hint.prefix ?? style.prefix
        style.suffix = hint.suffix ?? style.suffix
        style.text = hint.text ?? style.text
        style.empty = hint.empty ?? style.empty
        style.format = hint.format ?? style.format
        style.precision = hint.precision ?? style.precision
        style.open = hint.open ?? style.open
        style.delta = hint.delta ?? style.delta
        return style
    }

    private func label(_ template: String?, index: Int?) -> String {
        let value = template ?? ""
        guard let index else { return value }
        return value.replacingOccurrences(of: "{index}", with: String(index))
            .replacingOccurrences(of: "{slot}", with: String(index + 1))
    }

    private func children(_ node: InspectorNode, _ definition: InspectorTree.NodeType, _ style: Presentation)
        -> [InspectorNode] {
        if let element = definition.element, case let .array(values) = node.value {
            var hint = Presentation()
            hint.format = style.format
            hint.precision = style.precision
            return values.enumerated().map { index, sample in
                let prior = node.prior[index]
                let lifetime = sample["_lifetime"].integer
                let sameActor = definition.track == nil || (lifetime != nil && lifetime == prior["_lifetime"].integer)
                let id = node.id + "." + String(index) + (lifetime.map { "." + String($0) } ?? "")
                return InspectorNode(type: element, value: sample, prior: sameActor ? prior : .unavailable,
                                     id: id, hint: hint, index: index, actor: definition.track)
            }
        }
        return (definition.fields ?? []).map { field in
            InspectorNode(type: field.type, value: node.value[field.id], prior: node.prior[field.id],
                          id: node.id + "." + field.id, hint: field.view, index: node.index)
        }
    }

    private func format(_ number: Double, kind: String?, precision: Int?) -> String {
        let digits = kind == "integer" ? 0 : min(max(precision ?? 2, 0), 6)
        return String(format: "%.*f", locale: Locale(identifier: "en_US_POSIX"), Int32(digits), number)
    }

    private func scalar(_ node: InspectorNode, _ definition: InspectorTree.NodeType, _ style: Presentation) -> String {
        if case let .boolean(flag) = node.value { return flag ? "Yes" : "No" }
        guard let number = node.value.number else { return "" }
        if style.format == "hex32", let integer = node.value.integer, let word = UInt32(exactly: integer) {
            return String(format: "%08X", word)
        }
        let value = format(number, kind: definition.scalar, precision: style.precision)
        guard style.delta == true, let before = node.prior.number, before != number else { return value }
        let change = number - before
        return value + " (" + (change > 0 ? "+" : "") +
            format(change, kind: definition.scalar, precision: style.precision) + ")"
    }

    private func fragment(_ node: InspectorNode, includeLabel: Bool, depth: Int) -> String {
        guard depth < 24, let definition = schema.definition(node.type) else { return "" }
        if case .unavailable = node.value { return "" }
        let style = presentation(definition, node.hint)
        if style.layout == "hidden" { return "" }
        var text: String
        if let literal = style.text {
            text = label(literal, index: node.index)
        } else if definition.scalar != nil {
            text = scalar(node, definition, style)
        } else {
            text = children(node, definition, style).map { fragment($0, includeLabel: true, depth: depth + 1) }
                .filter { !$0.isEmpty }
                .joined(separator: style.separator ?? " ")
        }
        if text.isEmpty { text = style.empty ?? "" }
        guard !text.isEmpty else { return "" }
        text = (style.prefix ?? "") + text + (style.suffix ?? "")
        let title = label(style.label, index: node.index)
        return includeLabel && !title.isEmpty ? title + " " + text : text
    }

    func lines(_ node: InspectorNode, depth: Int = 0) -> [InspectorLine] {
        guard depth < 24, let definition = schema.definition(node.type) else { return [] }
        if case .unavailable = node.value { return [] }
        let style = presentation(definition, node.hint)
        if style.layout == "hidden" { return [] }
        let title = label(style.label, index: node.index)
        if style.layout == "inline" || style.text != nil || definition.scalar != nil {
            let value = fragment(node, includeLabel: false, depth: depth)
            return value.isEmpty ? [] : [InspectorLine(id: node.id, label: title, value: value)]
        }

        var contents = children(node, definition, style).flatMap { lines($0, depth: depth + 1) }
        if let actor = node.actor { contents += actorChanges(node, role: actor) }
        if contents.isEmpty, let empty = style.empty {
            contents = [InspectorLine(id: node.id + ".empty", label: "", value: empty)]
        }
        guard !contents.isEmpty else { return [] }
        if style.layout == "section", !title.isEmpty {
            return [InspectorLine(id: node.id, label: title, children: contents, disclosure: true, open: style.open ?? true)]
        }
        return title.isEmpty ? contents : [InspectorLine(id: node.id, label: title)] + contents
    }

    private func actorChanges(_ node: InspectorNode, role: String) -> [InspectorLine] {
        var result: [InspectorLine] = []
        func action(_ sample: InspectorSample) -> String? {
            guard let group = sample["action"]["group"].integer else { return nil }
            let number = sample["action"]["number"].integer
            return number.map { "\(group):\($0)" } ?? String(group)
        }
        if let before = action(node.prior), let current = action(node.value), before != current {
            result.append(InspectorLine(id: node.id + ".actionChange", label: "Action change", value: "\(before) → \(current)"))
        }
        if role == "monster" {
            if let slot = rootSample["quest"]["control"]["local_slot"].integer,
               let index = Int(exactly: slot),
               let distance = distanceXZ(node.value, rootSample["players"][index], monster: true) {
                result.append(InspectorLine(id: node.id + ".distance", label: "Hunter distance XZ",
                                            value: format(distance, kind: "float", precision: 2)))
            }
        } else if let moved = distanceXZ(node.value, node.prior, monster: false) {
            result.append(InspectorLine(id: node.id + ".movement", label: "Moved XZ",
                                        value: format(moved, kind: "float", precision: 2)))
        }
        return result
    }

    private func distanceXZ(_ a: InspectorSample, _ b: InspectorSample, monster: Bool) -> Double? {
        guard let zone = a["zone"].integer, zone != 255, b["zone"].integer == zone else { return nil }
        let p = monster ? a["work"]["position"] : a["position"]
        let q = b["position"]
        guard let px = p["x"].number, let pz = p["z"].number,
              let qx = q["x"].number, let qz = q["z"].number else { return nil }
        return hypot(px - qx, pz - qz)
    }
}
