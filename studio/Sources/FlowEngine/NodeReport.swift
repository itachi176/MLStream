import FlowModel

/// What there is for a node to work with.
public struct NodeReport: Sendable, Equatable {
  /// "things", "id", "text", as in `NodeType.needs`.
  public var before: Set<String>
  public var after: Set<String>
  /// Values that it may use, and those that it makes itself.
  public var values: [Value]
  public var gives: [Value]
  /// For each Detect before it, in order.
  public var things: [Things]
  /// Of a Detect: all names that its model knows. nil: only the model knows.
  public var labels: [String]?

  public struct Value: Sendable, Equatable {
    public let name: String
    public let isNumber: Bool
    public let isOfImage: Bool
    /// The node that makes it; nil: every thing has it.
    public let from: String?
    /// There is also "NAME car", "NAME truck", ...
    public let hasGroups: Bool
    /// All that a text can be; empty: anything.
    public let words: [String]

    public init(
      name: String, isNumber: Bool, isOfImage: Bool = false, from: String? = nil,
      hasGroups: Bool = false, words: [String] = []
    ) {
      self.name = name
      self.isNumber = isNumber
      self.isOfImage = isOfImage
      self.from = from
      self.hasGroups = hasGroups
      self.words = words
    }

    /// Is this the name of the value, or of one of its groups?
    public func covers(_ text: String) -> Bool {
      text == name || (hasGroups && text.hasPrefix(name + " "))
    }
  }

  public struct Things: Sendable, Equatable {
    public let from: String
    public let names: [String]?
  }

  public init(
    before: Set<String> = [], after: Set<String> = [], values: [Value] = [], gives: [Value] = [],
    things: [Things] = [], labels: [String]? = nil
  ) {
    self.before = before
    self.after = after
    self.values = values
    self.gives = gives
    self.things = things
    self.labels = labels
  }

  init(_ o: JSONObject) {
    let list = { (key: String) in o[key]?.arrayValue ?? [] }
    self.init(
      before: Set(list("before").compactMap(\.stringValue)),
      after: Set(list("after").compactMap(\.stringValue)),
      values: list("values").compactMap(Value.init), gives: list("gives").compactMap(Value.init),
      things: list("things").compactMap {
        guard let o = $0.objectValue, let from = o["from"]?.stringValue else { return nil }
        return Things(from: from, names: o["names"]?.arrayValue?.compactMap(\.stringValue))
      },
      labels: o["labels"]?.arrayValue?.compactMap(\.stringValue))
  }
}

extension NodeReport.Value {
  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let name = o["name"]?.stringValue else { return nil }
    self.init(
      name: name, isNumber: o["type"]?.stringValue == "number",
      isOfImage: o["of"]?.stringValue == "image", from: o["from"]?.stringValue,
      hasGroups: o["groups"]?.boolValue ?? false,
      words: o["words"]?.arrayValue?.compactMap(\.stringValue) ?? [])
  }
}
