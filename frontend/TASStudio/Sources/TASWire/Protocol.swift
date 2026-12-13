import Foundation

// Wire version 1. See docs/TAS-FRONTEND-PROTOCOL.md.
public struct ControllerInput: Equatable, Sendable {
    public var buttons: UInt16
    public var sticks: [Int16]

    public init(buttons: UInt16 = 0, sticks: [Int16] = [0, 0, 0, 0]) {
        self.buttons = buttons
        self.sticks = sticks
    }

    func encode() throws -> Data {
        guard sticks.count == 4, sticks.allSatisfy({ $0 != .min }) else {
            throw ProtocolError.invalidMessage("Expected four stick values in -32767...32767.")
        }
        var payload = Data()
        payload.appendBigEndian(buttons)
        for axis in sticks { payload.appendBigEndian(axis) }
        return payload
    }
}

public enum SoftwareKeyboardAction: UInt8, Decodable, Sendable {
    case change = 1, confirm, cancel
}

public struct SessionState: Decodable, Sendable {
    public enum Mode: String, Decodable, Sendable {
        case starting, paused, running, stepping, finished
    }

    public struct QueuedKeyboard: Decodable, Sendable {
        public let prompt: UInt32
        public let action: SoftwareKeyboardAction
    }

    public let mode: Mode
    public let checkpoint, limit: UInt64
    public let pending, live, canExport: Bool
    public let buttons: UInt16
    public let sticks: [Int16]
    public let inspection: CheckpointState?
    public let inspectorGroups: [InspectorGroup]?
    public let inspectorTree: InspectorTree?
    public let queuedKeyboard: QueuedKeyboard?
    public let supportsSavestates: Bool?
    public let supportsReplayRecording: Bool?

    public var canAdvance: Bool {
        mode == .paused && !pending && (limit == 0 || checkpoint < limit)
    }

    public var canUseSavestates: Bool { supportsSavestates == true && mode == .paused && !pending }
    public var canRecordFromHere: Bool { supportsReplayRecording == true && mode == .paused && !pending }
}

public struct InspectorGroup: Decodable, Identifiable, Sendable {
    public let id, label: String
    public let rows: [Row]

    public struct Row: Decodable, Identifiable, Sendable {
        public enum ValueType: String, Decodable, Sendable {
            case integer, float, boolean
        }

        public let id, label: String
        public let type: ValueType
        public let maxType: ValueType?
        public let unit: String?
        public let precision: Int
        public let delta: Bool?
    }
}

public enum InspectorValue: Decodable, Equatable, Sendable {
    case number(Double)
    case boolean(Bool)

    public init(from decoder: Decoder) throws {
        let value = try decoder.singleValueContainer()
        if let boolean = try? value.decode(Bool.self) { self = .boolean(boolean) }
        else { self = .number(try value.decode(Double.self)) }
    }
}

public struct CheckpointState: Decodable, Sendable {
    public let index, tick: UInt64
    public let town, questNumber, questPhase, questStage: UInt32?
    public let localSlot: Int?
    public let timerBits, gameRng, globalRng: [UInt32]?
    public let appliedInput: AppliedInput?
    public let rngDraws: RNGDraws?
    public let keyboard: KeyboardPrompt?
    public let players, enemies: [Entity?]?
    public let profileTree: InspectorSample?

    enum CodingKeys: String, CodingKey {
        case index, tick, town, players, enemies, keyboard
        case profileTree = "profile_tree"
        case questNumber = "quest_number", questPhase = "quest_phase", questStage = "quest_stage"
        case timerBits = "timer_bits", gameRng = "game_rng", globalRng = "global_rng"
        case localSlot = "local_slot", appliedInput = "applied_input", rngDraws = "rng_draws"
    }

    public struct KeyboardPrompt: Decodable, Sendable {
        public let id: UInt32
        public let maxChars: Int
        public let text: String

        enum CodingKeys: String, CodingKey {
            case id, text
            case maxChars = "max_chars"
        }
    }

    public struct AppliedInput: Decodable, Sendable {
        public let interval: UInt64
        public let buttons: UInt16
        public let sticks: [Int16]
    }

    public struct RNGDraws: Decodable, Sendable {
        public let game, global: UInt64
    }

    public struct Entity: Decodable, Sendable {
        public let readable: Bool
        public let lifetime: UInt64?
        public let positionBits: [UInt32]?
        public let zone, action, actionNo, hpBits: UInt32?
        public let networkId, maxHp, motionRateBits: UInt32?
        public let meleeAttack: MeleeAttack?
        public let commandTable: CommandTable?
        public let stamina, maxStamina: Int?
        public let profileRows: [String: [String: [InspectorValue]]]?
        public let buildup: [Buildup]?
        public let parts: [Part]?

        enum CodingKeys: String, CodingKey {
            case readable, zone, action, lifetime, stamina, buildup, parts
            case positionBits = "position_bits", actionNo = "action_no", hpBits = "hp_bits"
            case networkId = "network_id", maxHp = "max_hp", motionRateBits = "motion_rate_bits"
            case meleeAttack = "melee_attack", commandTable = "command_table"
            case maxStamina = "max_stamina"
            case profileRows = "profile_rows"
        }

        public struct MeleeAttack: Decodable, Sendable {
            public let number: UInt16
            public let motionValue: Int16
            public let opensInBits, activeTimeBits: UInt32

            enum CodingKeys: String, CodingKey {
                case number, motionValue = "motion_value", opensInBits = "opens_in_bits", activeTimeBits = "active_time_bits"
            }
        }

        public struct CommandTable: Decodable, Sendable {
            public let tableId: UInt32
            public let active: Bool
            public let frameStepBits: [UInt32]?
            public let delayBits: UInt32?
            public let entryCount: Int?
            public let matchedEntries: [Int]?
            public let entryTimingBits: [[UInt32]?]?

            enum CodingKeys: String, CodingKey {
                case active, tableId = "table_id", frameStepBits = "frame_step_bits", delayBits = "delay_bits"
                case entryCount = "entry_count", matchedEntries = "matched_entries", entryTimingBits = "entry_timing_bits"
            }
        }

        public struct Buildup: Decodable, Sendable {
            public let kind: String
            public let amount, threshold: Int
            public let active: Bool?
        }

        public struct Part: Decodable, Sendable {
            public let slot, remaining, cycles: Int
            public let severRemaining: Int?

            enum CodingKeys: String, CodingKey {
                case slot, remaining, cycles, severRemaining = "sever_remaining"
            }
        }
    }
}

public struct PreviewFrame: Sendable {
    public let number: UInt64
    public let width, height: Int
    public let bgra: Bool
    public let pixels: Data

    init(payload: Data) throws {
        let headerSize = 17
        guard payload.count >= headerSize else { throw ProtocolError.invalidMessage("Truncated preview frame.") }
        let width = Int(payload.bigEndian(UInt32.self, at: 8))
        let height = Int(payload.bigEndian(UInt32.self, at: 12))
        let pixelBytes = payload.count - headerSize
        let order = payload[payload.startIndex + 16]
        guard width > 0, height > 0, order <= 1, width <= pixelBytes / 4 / height,
              width * height * 4 == pixelBytes else {
            throw ProtocolError.invalidMessage("Invalid preview dimensions or pixel order.")
        }
        self.number = payload.bigEndian(UInt64.self, at: 0)
        self.width = width
        self.height = height
        self.bgra = order == 1
        self.pixels = payload.dropFirst(headerSize)
    }
}

public enum ProtocolError: LocalizedError {
    case invalidMessage(String)
    case rejected(String)
    case disconnected
    case timeout
    case replyTimeout(Int)
    case system(String, Int32)

    public var errorDescription: String? {
        switch self {
        case let .invalidMessage(message), let .rejected(message): return message
        case .disconnected: return "The game closed the connection."
        case .timeout: return "The game did not connect in time."
        case let .replyTimeout(seconds): return "The game did not reply within \(seconds) seconds."
        case let .system(operation, code):
            return "\(operation): \(NSError(domain: NSPOSIXErrorDomain, code: Int(code)).localizedDescription)"
        }
    }
}

extension Data {
    mutating func appendBigEndian<T: FixedWidthInteger>(_ value: T) {
        var bytes = value.bigEndian
        Swift.withUnsafeBytes(of: &bytes) { append(contentsOf: $0) }
    }

    func bigEndian<T: FixedWidthInteger>(_ type: T.Type, at offset: Int) -> T {
        withUnsafeBytes { T(bigEndian: $0.loadUnaligned(fromByteOffset: offset, as: type)) }
    }
}
