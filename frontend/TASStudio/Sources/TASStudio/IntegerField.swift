import AppKit
import SwiftUI

@MainActor
struct IntegerField: NSViewRepresentable {
    let label: String
    @Binding var value: Int
    let limits: ClosedRange<Int>

    @Environment(\.controlSize) private var controlSize
    @Environment(\.isEnabled) private var isEnabled

    func makeNSView(context: Context) -> NSTextField {
        let field = NSTextField(string: String(value))
        field.alignment = .right
        field.cell?.isScrollable = true
        field.controlSize = controlSize == .small ? .small : .regular
        field.font = .monospacedDigitSystemFont(ofSize: NSFont.systemFontSize(for: field.controlSize), weight: .regular)
        field.setAccessibilityLabel(label)
        field.delegate = context.coordinator
        let formatter = DraftFormatter()
        formatter.allowsNegative = limits.lowerBound < 0
        field.formatter = formatter
        return field
    }

    func updateNSView(_ field: NSTextField, context: Context) {
        context.coordinator.field = self
        field.isEnabled = isEnabled
        let text = String(value)
        if field.currentEditor() == nil, field.stringValue != text {
            field.stringValue = text
        }
    }

    func makeCoordinator() -> Coordinator { Coordinator(field: self) }

    @MainActor
    final class Coordinator: NSObject, NSTextFieldDelegate {
        var field: IntegerField

        init(field: IntegerField) { self.field = field }

        func control(_ control: NSControl, textView: NSTextView, doCommandBy command: Selector) -> Bool {
            guard command == #selector(NSStandardKeyBindingResponding.insertNewline(_:)) else { return false }
            return control.window?.makeFirstResponder(nil) == true
        }

        func controlTextDidEndEditing(_ notification: Notification) {
            guard let control = notification.object as? NSTextField else { return }
            let normalized = IntegerField.clampedValue(control.stringValue, to: field.limits)
            control.stringValue = String(normalized)
            if field.value != normalized { field.value = normalized }
        }
    }

    private final class DraftFormatter: Formatter {
        var allowsNegative = false

        override func string(for obj: Any?) -> String? { obj as? String }

        override func getObjectValue(_ object: AutoreleasingUnsafeMutablePointer<AnyObject?>?,
                                     for string: String,
                                     errorDescription error: AutoreleasingUnsafeMutablePointer<NSString?>?) -> Bool {
            guard IntegerField.acceptsDraft(string, allowsNegative: allowsNegative) else { return false }
            object?.pointee = string as NSString
            return true
        }

        override func isPartialStringValid(_ partialString: String,
                                           newEditingString: AutoreleasingUnsafeMutablePointer<NSString?>?,
                                           errorDescription: AutoreleasingUnsafeMutablePointer<NSString?>?) -> Bool {
            IntegerField.acceptsDraft(partialString, allowsNegative: allowsNegative)
        }
    }

    nonisolated static func acceptsDraft(_ text: String, allowsNegative: Bool) -> Bool {
        let negative = text.hasPrefix("-")
        guard allowsNegative || !negative else { return false }
        let digits = text.utf8.dropFirst(negative ? 1 : 0)
        return digits.allSatisfy { (48...57).contains($0) } &&
            (allowsNegative || digits.isEmpty || digits.contains { $0 != 48 })
    }

    nonisolated static func clampedValue(_ text: String, to limits: ClosedRange<Int>) -> Int {
        let value: Int
        if text.isEmpty || text == "-" {
            value = 0
        } else {
            value = Int(text) ?? (text.hasPrefix("-") ? limits.lowerBound : limits.upperBound)
        }
        return max(limits.lowerBound, min(limits.upperBound, value))
    }
}
