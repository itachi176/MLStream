public struct JSONError: Error, Equatable, Sendable {
  public let line: Int
  public let text: String
}

extension JSONValue {
  public init(parsing text: String) throws(JSONError) {
    var reader = JSONReader(text)
    self = try reader.readAll()
  }
}

/// Says in which line something is wrong, which Foundation's reader does not.
private struct JSONReader {
  private let bytes: [UInt8]
  private var at = 0
  private var depth = 0

  init(_ text: String) { bytes = Array(text.utf8) }

  mutating func readAll() throws(JSONError) -> JSONValue {
    let value = try readValue()
    skipSpace()
    if at < bytes.count { throw wrong("there is something after the end") }
    return value
  }

  private func wrong(_ text: String) -> JSONError {
    let line = bytes[..<min(at, bytes.count)].reduce(1) { $0 + ($1 == UInt8(ascii: "\n") ? 1 : 0) }
    return JSONError(line: line, text: text)
  }

  private var next: UInt8? { at < bytes.count ? bytes[at] : nil }

  private mutating func skipSpace() {
    while let c = next, c == 0x20 || c == 0x0A || c == 0x0D || c == 0x09 { at += 1 }
  }

  private mutating func take(_ c: Character) -> Bool {
    skipSpace()
    guard next == c.asciiValue else { return false }
    at += 1
    return true
  }

  private mutating func readValue() throws(JSONError) -> JSONValue {
    skipSpace()
    guard let c = next else { throw wrong("the file ends too early") }
    depth += 1
    defer { depth -= 1 }
    if depth > 100 { throw wrong("too many brackets in each other") }
    switch Character(UnicodeScalar(c)) {
    case "{": return .object(try readObject())
    case "[": return .array(try readArray())
    case "\"": return .string(try readString())
    case "t": return try readWord("true", .bool(true))
    case "f": return try readWord("false", .bool(false))
    case "n": return try readWord("null", .null)
    default: return .number(try readNumber())
    }
  }

  private mutating func readWord(_ word: String, _ value: JSONValue) throws(JSONError) -> JSONValue {
    guard bytes[at...].starts(with: word.utf8) else { throw wrong("expected a value") }
    at += word.utf8.count
    return value
  }

  private mutating func readObject() throws(JSONError) -> JSONObject {
    var object = JSONObject()
    at += 1
    if take("}") { return object }
    repeat {
      skipSpace()
      guard next == UInt8(ascii: "\"") else { throw wrong("expected a name in \"...\"") }
      let key = try readString()
      guard take(":") else { throw wrong("expected a : after \"\(key)\"") }
      object[key] = try readValue()
    } while take(",")
    guard take("}") else { throw wrong("expected a , or a }") }
    return object
  }

  private mutating func readArray() throws(JSONError) -> [JSONValue] {
    var array: [JSONValue] = []
    at += 1
    if take("]") { return array }
    repeat { array.append(try readValue()) } while take(",")
    guard take("]") else { throw wrong("expected a , or a ]") }
    return array
  }

  private mutating func readNumber() throws(JSONError) -> JSONNumber {
    let start = at
    while let c = next, "+-.eE0123456789".utf8.contains(c) { at += 1 }
    let text = String(decoding: bytes[start..<at], as: UTF8.self)
    guard text.first != "+", text.first != ".", let n = JSONNumber(text: text) else {
      at = start
      throw wrong("expected a value")
    }
    return n
  }

  private mutating func readString() throws(JSONError) -> String {
    var out: [UInt8] = []
    at += 1
    while let c = next {
      at += 1
      switch c {
      case UInt8(ascii: "\""): return String(decoding: out, as: UTF8.self)
      case UInt8(ascii: "\\"): out.append(contentsOf: try readEscape())
      case 0..<0x20:
        at -= 1
        throw wrong("a text has no end \"")
      default: out.append(c)
      }
    }
    throw wrong("a text has no end \"")
  }

  private mutating func readEscape() throws(JSONError) -> [UInt8] {
    guard let c = next else { throw wrong("the file ends too early") }
    at += 1
    switch Character(UnicodeScalar(c)) {
    case "\"", "\\", "/": return [c]
    case "n": return [0x0A]
    case "t": return [0x09]
    case "r": return [0x0D]
    case "b": return [0x08]
    case "f": return [0x0C]
    case "u":
      var units = [try readHex()]
      if UTF16.isLeadSurrogate(units[0]), bytes[at...].starts(with: "\\u".utf8) {
        at += 2
        units.append(try readHex())
      }
      return Array(String(decoding: units, as: UTF16.self).utf8)
    default: throw wrong("unknown \\ in a text")
    }
  }

  private mutating func readHex() throws(JSONError) -> UInt16 {
    guard at + 4 <= bytes.count,
      let n = UInt16(String(decoding: bytes[at..<at + 4], as: UTF8.self), radix: 16)
    else { throw wrong("expected four digits after \\u") }
    at += 4
    return n
  }
}
