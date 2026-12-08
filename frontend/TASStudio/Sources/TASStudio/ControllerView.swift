import SwiftUI
import TASWire

@MainActor
struct ControllerView: View {
    @ObservedObject var model: StudioModel
    private let buttonHeight: CGFloat = 34

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Controller").font(.headline)
                Spacer()
                Button("Clear Input") { model.clearInput() }
            }

            ViewThatFits(in: .horizontal) {
                controllerRow.fixedSize()
                ScrollView(.horizontal) {
                    controllerRow.fixedSize()
                }
            }
            .frame(maxWidth: .infinity)

            let prompt = model.session?.inspection?.keyboard
            SoftwareKeyboardView(model: model, prompt: prompt)
                .id([model.stateLoadCount, UInt64(prompt?.id ?? 0)])
        }
        .padding(14)
        .background(Color.secondary.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
        .disabled(model.session?.live != true)
    }

    private var controllerRow: some View {
        HStack(spacing: 6) {
            VStack(spacing: 5) { key(.zl); key(.l) }
            stick("Left stick", firstAxis: 0)
            diamond(top: .up, left: .left, right: .right, bottom: .down)
            VStack(spacing: 5) {
                HStack(spacing: 5) { key(.minus); key(.plus) }
                HStack(spacing: 5) { key(.lStick); key(.rStick) }
            }
            diamond(top: .x, left: .y, right: .a, bottom: .b)
            stick("Right stick", firstAxis: 2)
            VStack(spacing: 5) { key(.zr); key(.r) }
        }
    }

    private func diamond(top: PadButton, left: PadButton, right: PadButton, bottom: PadButton) -> some View {
        let rowSpacing: CGFloat = 3
        return VStack(spacing: rowSpacing) {
            key(top)
            HStack(spacing: buttonHeight + 2 * rowSpacing) { key(left); key(right) }
            key(bottom)
        }
    }

    private func key(_ button: PadButton) -> some View {
        let pressed = Binding(get: { model.displayedButtons & button.bit != 0 },
                              set: { model.setButton(button, pressed: $0) })
        let held = model.session?.live == true && model.input.buttons & button.bit != 0
        return Toggle(button.label, isOn: pressed)
            .toggleStyle(ControllerButtonStyle(width: button == .lStick || button == .rStick ? 44 : 40,
                                               height: buttonHeight, held: held))
    }

    private func stick(_ label: String, firstAxis: Int) -> some View {
        let axes = model.displayedStickValues
        let hardware = model.physicalStickValues
        let physical = model.session?.live == true ? (x: hardware[firstAxis], y: hardware[firstAxis + 1]) : nil
        return VStack(spacing: 4) {
            Text(label).font(.callout.weight(.medium))
            StickPad(label: label, x: axes[firstAxis], y: axes[firstAxis + 1], physical: physical) { x, y in
                model.setStick(startingAt: firstAxis, x: x, y: y)
            }
            axisEditor("X", stick: label, index: firstAxis)
            axisEditor("Y", stick: label, index: firstAxis + 1)
        }
    }

    private func axisEditor(_ axis: String, stick: String, index: Int) -> some View {
        let value = Binding(get: { model.displayedStickValues[index] },
                            set: { model.setStickAxis(index, value: $0) })
        let limit = StudioModel.stickLimit
        return HStack(spacing: 4) {
            Text(axis)
                .font(.caption.monospaced())
                .accessibilityHidden(true)
            IntegerField(label: "\(stick) \(axis) raw value", value: value, limits: -limit...limit)
                .frame(width: 56)
                .accessibilityHint("Leaving the field applies a value from -32767 to 32767. Blank and minus become zero.")
            Stepper("Adjust \(stick) \(axis) by one", value: value, in: -limit...limit)
                .labelsHidden()
        }
        .controlSize(.small)
    }
}

@MainActor
private struct SoftwareKeyboardView: View {
    @ObservedObject var model: StudioModel
    let prompt: CheckpointState.KeyboardPrompt?
    @State private var draft = ""
    @FocusState private var editing: Bool

    private var selection: SoftwareKeyboardAction? {
        guard let queued = model.session?.queuedKeyboard, queued.prompt == prompt?.id else { return nil }
        return queued.action
    }

    private var validText: Bool {
        let maxChars = prompt?.maxChars ?? 0
        return (maxChars == 0 || draft.unicodeScalars.count <= maxChars) &&
            draft.utf8.count < 2000 && !draft.utf8.contains { $0 < 0x20 || $0 == 0x7f }
    }

    private var textLimitHelp: String {
        if let maxChars = prompt?.maxChars, maxChars > 0 {
            return "Use up to \(maxChars) characters and 1,999 UTF-8 bytes on one line."
        }
        return "Use up to 1,999 UTF-8 bytes on one line."
    }

    var body: some View {
        let invalidText = model.canUseSoftwareKeyboard && !validText
        HStack(spacing: 6) {
            let field = Binding(get: { model.session?.live == true ? draft : (prompt?.text ?? "") },
                                set: { draft = $0 })
            TextField("Software keyboard", text: field)
                .focused($editing)
                .onSubmit { select(.confirm) }
                .overlay {
                    if invalidText {
                        RoundedRectangle(cornerRadius: 4).strokeBorder(Color.orange)
                            .allowsHitTesting(false)
                    }
                }
                .accessibilityHint(invalidText ? textLimitHelp : "")
            action("Set Text", .change)
            action("Confirm", .confirm)
            action("Cancel", .cancel)
        }
        .disabled(!model.canUseSoftwareKeyboard)
        .task(id: prompt?.text) {
            if !editing { draft = prompt?.text ?? "" }
        }
    }

    private func action(_ title: String, _ action: SoftwareKeyboardAction) -> some View {
        let selected = Binding(get: { selection == action },
                               set: { select($0 ? action : nil) })
        return Toggle(title, isOn: selected)
            .toggleStyle(ControllerButtonStyle(width: 72, height: 30, held: false))
            .disabled(action != .cancel && !validText && selection != action)
    }

    private func select(_ action: SoftwareKeyboardAction?) {
        guard let prompt, action == nil || action == .cancel || validText else { return }
        editing = false
        model.setSoftwareKeyboard(action, text: draft, prompt: prompt.id)
    }
}

@MainActor
private struct ControllerButtonStyle: ToggleStyle {
    let width: CGFloat
    let height: CGFloat
    let held: Bool

    func makeBody(configuration: Configuration) -> some View {
        let shape = RoundedRectangle(cornerRadius: 6)
        return Button { configuration.isOn.toggle() } label: {
            configuration.label
                .font(.callout.weight(.semibold))
                .foregroundStyle(configuration.isOn ? Color.white : Color.primary)
                .frame(width: width, height: height)
                .background(configuration.isOn ? Color.accentColor : Color.secondary.opacity(0.15), in: shape)
                .overlay(shape.strokeBorder(held ? Color.accentColor : Color.clear))
                .contentShape(shape)
        }
        .buttonStyle(.plain)
        .accessibilityValue(configuration.isOn ? "Pressed" : held ? "Pressed by keyboard or gamepad" : "Released")
    }
}

@MainActor
private struct StickPad: View {
    let label: String
    let x: Int
    let y: Int
    let physical: (x: Int, y: Int)?
    let onChange: (Int, Int) -> Void

    private let size: CGFloat = 96
    private let radius: CGFloat = 42

    var body: some View {
        let limit = CGFloat(StudioModel.stickLimit)
        let position = "X \(x), Y \(y)"
        ZStack {
            Rectangle()
                .fill(Color.secondary.opacity(0.08))
                .overlay(Rectangle().strokeBorder(Color.secondary.opacity(0.35)))
                .frame(width: radius * 2, height: radius * 2)
            Rectangle().fill(Color.secondary.opacity(0.35)).frame(width: radius * 2, height: 1)
            Rectangle().fill(Color.secondary.opacity(0.35)).frame(width: 1, height: radius * 2)
            Circle().strokeBorder(Color.secondary.opacity(0.5)).frame(width: radius * 2, height: radius * 2)
            Circle()
                .fill(Color.accentColor)
                .frame(width: 9, height: 9)
                .offset(x: CGFloat(x) / limit * radius, y: -CGFloat(y) / limit * radius)
            if let physical {
                Circle()
                    .fill(Color(red: 0.43, green: 0.74, blue: 1))
                    .frame(width: 6, height: 6)
                    .offset(x: CGFloat(physical.x) / limit * radius, y: -CGFloat(physical.y) / limit * radius)
            }
        }
        .frame(width: size, height: size)
        .contentShape(Rectangle())
        .gesture(DragGesture(minimumDistance: 0).onChanged { drag in
            let xFraction = (drag.location.x - size / 2) / radius
            let yFraction = (size / 2 - drag.location.y) / radius
            onChange(rawAxis(xFraction), rawAxis(yFraction))
        })
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("\(label) pad")
        .accessibilityValue(physical.map { "\(position). Keyboard and gamepad X \($0.x), Y \($0.y)." } ?? position)
    }

    private func rawAxis(_ fraction: CGFloat) -> Int {
        Int((min(1, max(-1, fraction)) * CGFloat(StudioModel.stickLimit)).rounded())
    }
}
