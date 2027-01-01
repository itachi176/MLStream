import FlowModel

public struct Setting: Sendable, Equatable, Identifiable {
  public enum Kind: Sendable, Equatable {
    case pick([Option])
    case number(min: Double, max: Double, step: Double, unit: String?)
    case on
    case text
    case json
  }

  public struct Option: Sendable, Equatable, Identifiable {
    public var id: String { value }
    public let value: String
    public let label: String
    public let isReady: Bool
  }

  public var id: String { key }
  public let key: String
  public let label: String
  public let kind: Kind
  public let standard: JSONValue
  /// What to show in place of a line of text, for `text` and `json`.
  public let editor: String?
  /// Rarely changed.
  public let isMore: Bool
  /// Another setting and its values with which this one means something.
  fileprivate let only: (key: String, values: [String])?

  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let key = o["key"]?.stringValue else { return nil }
    self.key = key
    label = o["label"]?.stringValue ?? key
    standard = o["default"] ?? .null
    editor = o["editor"]?.stringValue
    isMore = o["more"]?.boolValue ?? false
    only = o["only"]?.stringValue.flatMap {
      let parts = $0.split(separator: "=", maxSplits: 1).map(String.init)
      return parts.count == 2 ? (parts[0], parts[1].split(separator: "|").map(String.init)) : nil
    }
    switch o["type"]?.stringValue {
    case "pick": kind = .pick(o["options"]?.arrayValue?.compactMap(Option.init) ?? [])
    case "number":
      kind = .number(
        min: o["min"]?.doubleValue ?? 0, max: o["max"]?.doubleValue ?? 1,
        step: o["step"]?.doubleValue ?? 1, unit: o["unit"]?.stringValue)
    case "on": kind = .on
    case "text": kind = .text
    default: kind = .json
    }
  }

  public static func == (a: Self, b: Self) -> Bool {
    a.key == b.key && a.label == b.label && a.kind == b.kind && a.standard == b.standard
      && a.editor == b.editor && a.isMore == b.isMore && a.only?.key == b.only?.key
      && a.only?.values == b.only?.values
  }
}

extension Setting.Option {
  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let value = o["value"]?.stringValue else { return nil }
    self.init(
      value: value, label: o["label"]?.stringValue ?? value, isReady: o["ready"]?.boolValue ?? true)
  }
}

extension Setting {
  public func value(in node: Node) -> JSONValue { node.settings[key] ?? standard }

  /// Does it mean something only with some values of `other`?
  public func dependsOn(_ other: Setting) -> Bool { only?.key == other.key }
}

extension NodeType {
  /// Does this setting mean something, with the others as they are?
  public func uses(_ setting: Setting, in node: Node) -> Bool {
    guard let only = setting.only, let other = settings.first(where: { $0.key == only.key })
    else { return true }
    return only.values.contains(other.value(in: node).stringValue ?? "")
  }
}

