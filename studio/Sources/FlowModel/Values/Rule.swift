/// A test of Filter and If: {"f": "score", "op": ">=", "v": 0.7}. Keys that
/// we do not know stay.
public struct Rule: Sendable, Equatable {
  public private(set) var json: JSONObject

  public init?(_ json: JSONValue) {
    guard let o = json.objectValue else { return nil }
    self.json = o
  }

  public init(name: String, sign: String, value: JSONValue) {
    json = JSONObject([("f", .string(name)), ("op", .string(sign)), ("v", value)])
  }

  /// Of the value.
  public var name: String {
    get { json["f"]?.stringValue ?? "" }
    set { json["f"] = .string(newValue) }
  }

  public var sign: String {
    get { json["op"]?.stringValue ?? "" }
    set { json["op"] = .string(newValue) }
  }

  public var value: JSONValue {
    get { json["v"] ?? "" }
    set { json["v"] = newValue }
  }

  /// The value of the thing around it: of the car that a plate is on.
  public var isOfParent: Bool {
    get { json["of"] != nil }
    set { json["of"] = newValue ? "parent" : nil }
  }
}

extension JSONValue {
  /// nil: something else than tests.
  public var rules: [Rule]? {
    guard let list = arrayValue else { return nil }
    let rules = list.compactMap(Rule.init)
    return rules.count == list.count ? rules : nil
  }

  public init(_ rules: [Rule]) { self = .array(rules.map { .object($0.json) }) }
}
