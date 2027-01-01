import CoreGraphics
import FlowModel

/// A repair that the engine proposes. The list is at the top of
/// libs/mlstreamflow/mlflowissues.c.
public enum Fix: Sendable, Equatable {
  // changes of the flow
  case value(setting: String, JSONValue?, say: String?)
  case addBefore(type: String, node: String)
  case addAfter(type: String, WireEnd)
  case addSource(type: String)
  case removeNode(String)
  case removeWire(Wire)
  case connect(Wire)
  case turnOn(String)
  // for the user
  case show(setting: String?, line: Int?)
  case chooseFile(setting: String, old: String?, source: Int?)
  case makeFolder(String)
  case password(source: Int?)
  case again
  /// Something to do outside of the app; `run`: the command for it.
  case guide(String, run: String?)

  /// nil: a newer engine knows something that we do not. The text still helps.
  init?(_ json: JSONValue) {
    guard let o = json.objectValue else { return nil }
    let text = { (key: String) in o[key]?.stringValue }
    let number = { (key: String) in o[key]?.doubleValue.map { Int($0) } }
    switch text("do") {
    case "value":
      guard let setting = text("setting") else { return nil }
      self = .value(setting: setting, o["value"] == .null ? nil : o["value"], say: text("say"))
    case "add":
      guard let type = text("type") else { return nil }
      if let node = text("before") {
        self = .addBefore(type: type, node: node)
      } else if let end = text("after") {
        self = .addAfter(type: type, WireEnd(text: end))
      } else {
        self = .addSource(type: type)
      }
    case "remove":
      if let node = text("node") {
        self = .removeNode(node)
      } else if let ends = o["wire"]?.arrayValue?.compactMap(\.stringValue), ends.count == 2 {
        self = .removeWire(Wire(from: WireEnd(text: ends[0]), to: ends[1]))
      } else {
        return nil
      }
    case "wire":
      guard let from = text("from"), let to = text("to") else { return nil }
      self = .connect(Wire(from: WireEnd(text: from), to: to))
    case "on":
      guard let node = text("node") else { return nil }
      self = .turnOn(node)
    case "setting": self = .show(setting: text("setting"), line: number("line"))
    case "file":
      guard let setting = text("setting") else { return nil }
      self = .chooseFile(setting: setting, old: text("old"), source: number("source"))
    case "folder":
      guard let path = text("path") else { return nil }
      self = .makeFolder(path)
    case "password": self = .password(source: number("source"))
    case "again": self = .again
    case "guide": self = .guide(text("about") ?? "", run: text("run"))
    default: return nil
    }
  }

  public var changesFlow: Bool {
    switch self {
    case .value, .addBefore, .addAfter, .addSource, .removeNode, .removeWire, .connect, .turnOn: true
    default: false
    }
  }
}

extension Flow {
  /// `node`: the one that the issue is about. Returns the node to look at now.
  @discardableResult
  public mutating func apply(_ fix: Fix, to node: String?, catalog: Catalog) -> String? {
    switch fix {
    case .value(let setting, let value, _):
      if let node { set(setting, of: node, to: value) }
      return node
    case .addBefore(let type, let next):
      return add(type, before: next, port: catalog[type]?.firstPort)
    case .addAfter(let type, let end): return add(type, after: end)
    case .addSource(let type): return addSource(type)
    case .removeNode(let id): remove([id])
    case .removeWire(let wire): disconnect(wire)
    case .connect(let wire):
      connect(wire)
      return wire.to
    case .turnOn(let id):
      self[id]?.isOff = false
      return id
    default: break
    }
    return nil
  }

  /// In front of all, wired to the first node that waits for a wire.
  public mutating func addSource(_ type: String) -> String {
    let first = inOrder.first { wires(into: $0).isEmpty }
    let left = places.values.map(\.x).min() ?? CanvasGrid.column
    let y = first.flatMap { places[$0]?.y } ?? 0
    let id = add(type, at: CGPoint(x: left - CanvasGrid.column, y: y))
    if let i = nodes.firstIndex(where: { $0.id == id }) { nodes.insert(nodes.remove(at: i), at: 0) }
    if let first { connect(Wire(from: WireEnd(id), to: first)) }
    return id
  }
}
