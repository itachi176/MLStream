import CoreGraphics

public struct Node: Sendable, Equatable, Identifiable {
  public let id: String
  public var type: String
  /// Only what is not the default, as in the file.
  public var settings: JSONObject
  public var isOff: Bool
  /// The node in the file, with what we do not know.
  let original: JSONObject

  public init(id: String, type: String, settings: JSONObject = JSONObject(), isOff: Bool = false) {
    self.init(id: id, type: type, settings: settings, isOff: isOff, original: JSONObject())
  }

  init(id: String, type: String, settings: JSONObject, isOff: Bool, original: JSONObject) {
    self.id = id
    self.type = type
    self.settings = settings
    self.isOff = isOff
    self.original = original
  }

  /// A copy with another id.
  func copy(id: String) -> Node {
    Node(id: id, type: type, settings: settings, isOff: isOff, original: original)
  }
}

/// Where a wire starts: a node, or one of its outputs ("any:yes").
public struct WireEnd: Sendable, Hashable, CustomStringConvertible {
  public var node: String
  public var port: String?

  public init(_ node: String, port: String? = nil) {
    self.node = node
    self.port = port
  }

  public init(text: String) {
    let parts = text.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
    self.init(String(parts.first ?? ""), port: parts.count > 1 ? String(parts[1]) : nil)
  }

  public var description: String { port.map { "\(node):\($0)" } ?? node }
}

public struct Wire: Sendable, Hashable {
  public var from: WireEnd
  public var to: String

  public init(from: WireEnd, to: String) {
    self.from = from
    self.to = to
  }
}
