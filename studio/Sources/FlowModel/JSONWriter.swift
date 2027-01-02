extension JSONValue {
  /// On one line.
  public var text: String {
    switch self {
    case .null: "null"
    case .bool(let b): b ? "true" : "false"
    case .number(let n): n.text
    case .string(let s): Self.quote(s)
    case .array(let a): "[" + a.map(\.text).joined(separator: ", ") + "]"
    case .object(let o):
      "{" + o.pairs.map { Self.quote($0.key) + ": " + $0.value.text }.joined(separator: ", ") + "}"
    }
  }

  /// For people: what fits on a line is on one line.
  public func pretty(indent: Int = 0, width: Int = 80) -> String {
    let line = text
    let inner = String(repeating: " ", count: indent + 2)
    let outer = String(repeating: " ", count: indent)
    if indent > 0, line.count + indent <= width { return line }
    switch self {
    case .array(let a) where !a.isEmpty:
      return "[\n"
        + a.map { inner + $0.pretty(indent: indent + 2, width: width) }.joined(separator: ",\n")
        + "\n\(outer)]"
    case .object(let o) where !o.isEmpty:
      return "{\n"
        + o.pairs.map {
          inner + Self.quote($0.key) + ": " + $0.value.pretty(indent: indent + 2, width: width)
        }.joined(separator: ",\n") + "\n\(outer)}"
    default: return line
    }
  }

  private static func quote(_ s: String) -> String {
    var out = "\""
    for c in s.unicodeScalars {
      switch c {
      case "\"": out += "\\\""
      case "\\": out += "\\\\"
      case "\n": out += "\\n"
      case "\t": out += "\\t"
      case "\r": out += "\\r"
      case "\u{0}"..<"\u{20}":
        let hex = String(c.value, radix: 16)
        out += "\\u" + String(repeating: "0", count: 4 - hex.count) + hex
      default: out.unicodeScalars.append(c)
      }
    }
    return out + "\""
  }
}
