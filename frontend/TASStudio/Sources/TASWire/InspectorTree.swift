import Foundation

public struct InspectorTree: Decodable, Sendable {
    public let root: Int
    public let types: [NodeType]

    public struct NodeType: Decodable, Sendable {
        public let scalar, track: String?
        public let target, element: Int?
        public let fields: [Field]?
        public let view: Presentation?
    }

    public struct Field: Decodable, Sendable {
        public let id: String
        public let type: Int
        public let view: Presentation?
    }

    public struct Presentation: Decodable, Sendable {
        public var label, layout, separator, prefix, suffix, text, empty, format: String?
        public var precision: Int?
        public var open, delta: Bool?

        public init() {}
    }

    public func definition(_ index: Int) -> NodeType? {
        var index = index
        for _ in types.indices {
            guard types.indices.contains(index) else { return nil }
            let definition = types[index]
            guard let target = definition.target else { return definition }
            index = target
        }
        return nil
    }
}

public enum InspectorSample: Decodable, Sendable {
    case unavailable
    case integer(Int64)
    case float(Double)
    case boolean(Bool)
    case object([String: InspectorSample])
    case array([InspectorSample])

    public init(from decoder: Decoder) throws {
        let value = try decoder.singleValueContainer()
        if value.decodeNil() { self = .unavailable }
        else if let flag = try? value.decode(Bool.self) { self = .boolean(flag) }
        else if let integer = try? value.decode(Int64.self) { self = .integer(integer) }
        else if let number = try? value.decode(Double.self) { self = .float(number) }
        else if let values = try? value.decode([InspectorSample].self) { self = .array(values) }
        else { self = .object(try value.decode([String: InspectorSample].self)) }
    }

    public subscript(key: String) -> InspectorSample {
        guard case let .object(values) = self else { return .unavailable }
        return values[key] ?? .unavailable
    }

    public subscript(index: Int) -> InspectorSample {
        guard case let .array(values) = self, values.indices.contains(index) else { return .unavailable }
        return values[index]
    }

    public var integer: Int64? {
        guard case let .integer(value) = self else { return nil }
        return value
    }

    public var number: Double? {
        switch self {
        case let .integer(value): return Double(value)
        case let .float(value): return value
        default: return nil
        }
    }
}
