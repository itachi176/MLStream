/// JSON as it is in the file: objects keep the order of their keys and numbers
/// their text, so that what the app does not touch stays as it was.
public enum JSONValue: Sendable, Equatable {
  case null
  case bool(Bool)
  case number(JSONNumber)
  case string(String)
  case array([JSONValue])
  case object(JSONObject)
}

/// "0.50" stays "0.50", but is equal to 0.5.
public struct JSONNumber: Sendable, Equatable {
  public let text: String
  public let value: Double

  public init?(text: String) {
    guard let value = Double(text), value.isFinite else { return nil }
    self.text = text
    self.value = value
  }

  public init(_ value: Double) {
    self.value = value
    text =
      value == value.rounded() && abs(value) < 1e15
      ? String(Int64(value)) : String(value)
  }

  public static func == (a: Self, b: Self) -> Bool { a.value == b.value }
}

public struct JSONObject: Sendable {
  public private(set) var keys: [String] = []
  private var values: [String: JSONValue] = [:]

  public init() {}

  public init(_ pairs: [(String, JSONValue)]) {
    for (key, value) in pairs { self[key] = value }
  }

  /// A new key goes to the end; nil removes it.
  public subscript(key: String) -> JSONValue? {
    get { values[key] }
    set {
      if newValue == nil {
        keys.removeAll { $0 == key }
      } else if values[key] == nil {
        keys.append(key)
      }
      values[key] = newValue
    }
  }

  public var isEmpty: Bool { keys.isEmpty }
  public var pairs: [(key: String, value: JSONValue)] {
    keys.map { ($0, values[$0]!) }
  }
}

/// The order of the keys means nothing.
extension JSONObject: Equatable {
  public static func == (a: Self, b: Self) -> Bool { a.values == b.values }
}

extension JSONValue {
  public var stringValue: String? {
    if case .string(let s) = self { s } else { nil }
  }
  public var doubleValue: Double? {
    if case .number(let n) = self { n.value } else { nil }
  }
  public var boolValue: Bool? {
    if case .bool(let b) = self { b } else { nil }
  }
  public var arrayValue: [JSONValue]? {
    if case .array(let a) = self { a } else { nil }
  }
  public var objectValue: JSONObject? {
    if case .object(let o) = self { o } else { nil }
  }

  public static func number(_ value: Double) -> JSONValue { .number(JSONNumber(value)) }

  /// The same with every text `old` in it replaced.
  public func replacing(_ old: String, with new: String) -> JSONValue {
    switch self {
    case .string(old): .string(new)
    case .array(let a): .array(a.map { $0.replacing(old, with: new) })
    case .object(let o):
      .object(JSONObject(o.pairs.map { ($0.key, $0.value.replacing(old, with: new)) }))
    default: self
    }
  }
}

extension JSONValue: ExpressibleByStringLiteral, ExpressibleByBooleanLiteral,
  ExpressibleByFloatLiteral, ExpressibleByIntegerLiteral, ExpressibleByArrayLiteral,
  ExpressibleByDictionaryLiteral
{
  public init(stringLiteral value: String) { self = .string(value) }
  public init(booleanLiteral value: Bool) { self = .bool(value) }
  public init(floatLiteral value: Double) { self = .number(value) }
  public init(integerLiteral value: Int) { self = .number(Double(value)) }
  public init(arrayLiteral elements: JSONValue...) { self = .array(elements) }
  public init(dictionaryLiteral elements: (String, JSONValue)...) {
    self = .object(JSONObject(elements))
  }
}
