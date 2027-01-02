import CoreGraphics

/// A flow as it is in the file. What the app does not know stays in it.
public struct Flow: Sendable, Equatable {
  public static let version = 1.0

  public var name: String?
  public var nodes: [Node]
  public var wires: [Wire]
  /// Where the nodes are on the canvas: `ui` in the file.
  public var places: [String: CGPoint]
  /// Of a sample flow, until it is not needed any more.
  public private(set) var guide: FlowGuide?
  private let original: JSONObject

  public init(name: String? = nil, nodes: [Node] = [], wires: [Wire] = []) {
    self.name = name
    self.nodes = nodes
    self.wires = wires
    places = [:]
    original = JSONObject([("version", .number(Self.version))])
  }

  public subscript(id: String) -> Node? {
    get { nodes.first { $0.id == id } }
    set {
      guard let i = nodes.firstIndex(where: { $0.id == id }), let newValue else { return }
      nodes[i] = newValue
    }
  }
}

// MARK: - File

extension Flow {
  public enum Problem: Error, Equatable, Sendable {
    /// No flow at all: what, and where.
    case unreadable(String, line: Int?)
    /// Made by a newer app.
    case newer
  }

  public init(text: String) throws(Problem) {
    let root: JSONValue
    do { root = try JSONValue(parsing: text) } catch {
      throw .unreadable(error.text, line: error.line)
    }
    guard let object = root.objectValue, let version = object["version"]?.doubleValue else {
      throw .unreadable("this is not a flow: it has no version", line: nil)
    }
    if version > Self.version { throw .newer }
    original = object
    name = object["name"]?.stringValue
    nodes = try Self.readNodes(object["nodes"])
    wires = try Self.readWires(object["wires"])
    places = [:]
    guide = FlowGuide(object["ui"]?.objectValue?[FlowGuide.key])
    for (id, place) in object["ui"]?.objectValue?.pairs ?? [] {
      if let point = Self.point(place) { places[id] = point }
    }
  }

  private static func readNodes(_ list: JSONValue?) throws(Problem) -> [Node] {
    guard let list else { return [] }
    guard let array = list.arrayValue else {
      throw .unreadable("\"nodes\" is not a list", line: nil)
    }
    var nodes: [Node] = []
    for (i, item) in array.enumerated() {
      guard let o = item.objectValue, let id = o["id"]?.stringValue, !id.isEmpty,
        let type = o["type"]?.stringValue
      else { throw .unreadable("node \(i + 1) has no id or no type", line: nil) }
      if nodes.contains(where: { $0.id == id }) {
        throw .unreadable("two nodes have the id \"\(id)\"", line: nil)
      }
      if let set = o["set"], set.objectValue == nil {
        throw .unreadable("the settings of \"\(id)\" are not {...}", line: nil)
      }
      nodes.append(
        Node(
          id: id, type: type, settings: o["set"]?.objectValue ?? JSONObject(),
          isOff: o["off"]?.boolValue ?? false, original: o))
    }
    return nodes
  }

  private static func readWires(_ list: JSONValue?) throws(Problem) -> [Wire] {
    guard let list else { return [] }
    guard let array = list.arrayValue else {
      throw .unreadable("\"wires\" is not a list", line: nil)
    }
    var wires: [Wire] = []
    for (i, item) in array.enumerated() {
      guard let ends = item.arrayValue, ends.count == 2, let from = ends[0].stringValue,
        let to = ends[1].stringValue
      else { throw .unreadable("wire \(i + 1) is not [\"from\", \"to\"]", line: nil) }
      wires.append(Wire(from: WireEnd(text: from), to: to))
    }
    return wires
  }

  private static func point(_ value: JSONValue) -> CGPoint? {
    guard let a = value.arrayValue, a.count == 2, let x = a[0].doubleValue,
      let y = a[1].doubleValue
    else { return nil }
    return CGPoint(x: x, y: y)
  }

  public mutating func dropGuide() { guide = nil }

  public var json: JSONValue {
    var root = original
    if name != root["name"]?.stringValue { root["name"] = name.map(JSONValue.string) }
    root["nodes"] = .array(nodes.map { .object(Self.write($0)) })
    root["wires"] = .array(wires.map { [.string($0.from.description), .string($0.to)] })
    var ui = original["ui"]?.objectValue ?? JSONObject()
    for (id, value) in ui.pairs where Self.point(value) != nil && places[id] == nil {
      ui[id] = nil
    }
    if guide == nil, FlowGuide(ui[FlowGuide.key]) != nil { ui[FlowGuide.key] = nil }
    for node in nodes {
      if let p = places[node.id] { ui[node.id] = [.number(p.x), .number(p.y)] }
    }
    if !ui.isEmpty || original["ui"] != nil { root["ui"] = .object(ui) }
    return .object(root)
  }

  public var text: String { json.pretty() + "\n" }

  private static func write(_ node: Node) -> JSONObject {
    var o = node.original
    o["id"] = .string(node.id)
    o["type"] = .string(node.type)
    if node.isOff != (o["off"]?.boolValue ?? false) { o["off"] = node.isOff ? true : nil }
    if !node.settings.isEmpty || o["set"] != nil { o["set"] = .object(node.settings) }
    return o
  }
}
