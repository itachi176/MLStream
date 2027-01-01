import CoreGraphics
import FlowEngine
import FlowModel
import Foundation

/// Where a new node goes.
public enum NodeTarget: Hashable, Sendable {
  case after(WireEnd)
  case on(Wire)
  /// In flow coordinates.
  case free(CGPoint)
}

/// What the user does on the canvas and in the menus.
extension FlowDocument {
  public func add(_ type: String, _ target: NodeTarget) {
    var id = ""
    edit("Add \(catalog[type]?.title ?? type)") { flow in
      switch target {
      case .after(let end): id = flow.add(type, after: end)
      case .on(let wire): id = flow.add(type, on: wire, port: catalog[type]?.firstPort)
      case .free(let place): id = flow.add(type, at: place)
      }
    }
    choose(id)
  }

  /// A click in the list of nodes: behind the chosen node, else where there is
  /// room.
  public func add(_ type: String, near place: CGPoint) {
    guard let node = selected, catalog[type]?.group != "Source" else {
      return add(type, .free(place))
    }
    if catalog[node.type]?.isOutput != true {
      return add(type, .after(WireEnd(node.id, port: catalog[node.type]?.firstPort)))
    }
    if let before = flow.wires(into: node.id).first {
      return add(type, .after(before.from))
    }
    add(type, .free(place))
  }

  /// Can this node work with what is there at the place?
  public func isReady(_ type: NodeType, for target: NodeTarget) -> Bool {
    let from: String
    switch target {
    case .after(let end): from = end.node
    case .on(let wire): from = wire.from.node
    case .free: return true
    }
    return type.needs.isSubset(of: report.nodes[from]?.after ?? [])
  }

  public func choose(_ id: String, setting: String? = nil) {
    selection = [id]
    askedPassword = nil
    shownSetting = setting
    isPanelOpen = true
    canvas.reveal(id, in: flow, panelIsOpen: true)
  }

  public func connect(_ wire: Wire) {
    if flow.makesCircle(wire) {
      note = "This would make a circle. Images must go from Source to the end."
      return
    }
    edit("Connect") { $0.connect(wire) }
  }

  /// `wire`: a single node that has no wires is put into this one.
  public func move(
    _ ids: Set<String>, by delta: CGSize, into wire: Wire? = nil, key: String? = nil
  ) {
    edit("Move", key: key) { flow in
      flow.move(ids, by: delta)
      guard let wire, let id = ids.first, let node = flow[id] else { return }
      flow.insert(id, on: wire, port: catalog[node.type]?.firstPort)
    }
  }

  public func arrange() { edit("Tidy up") { $0.arrange() } }

  public func deleteSelection() {
    if let wire = selectedWire {
      edit("Delete Wire") { $0.disconnect(wire) }
    } else if !selection.isEmpty {
      let ids = selection
      edit("Delete") { $0.remove(ids) }
    }
  }

  public func setOn(_ isOn: Bool, _ ids: Set<String>) {
    edit(isOn ? "Turn On" : "Turn Off") { flow in
      for id in ids { flow[id]?.isOff = !isOn }
    }
  }

  // MARK: Copies

  public var copied: String? { selection.isEmpty ? nil : flow.part(selection).text }

  public func paste(_ text: String) {
    guard let part = try? Flow(text: text), !part.nodes.isEmpty else { return }
    paste(part, name: "Paste")
  }

  public func duplicate() {
    if !selection.isEmpty { paste(flow.part(selection), name: "Duplicate") }
  }

  private func paste(_ part: Flow, name: String) {
    var ids: Set<String> = []
    edit(name) { ids = $0.paste(part) }
    selection = ids
  }

  // MARK: Settings

  /// The value that the engine takes anyway is not written. `part`: what is
  /// changed in a long one; another part is another step to undo.
  public func set(_ setting: Setting, of id: String, to value: JSONValue, part: String? = nil) {
    let new = value == setting.standard ? nil : value
    if let node = flow[id] { trustTyping(value, over: setting.value(in: node), setting) }
    let key = "\(id).\(setting.key)" + (part.map { ".\($0)" } ?? "")
    edit("Change \(setting.label)", key: key) { $0.set(setting.key, of: id, to: new) }
  }

  /// A model of the user, read in the same way as the one before.
  public func useModel(_ url: URL, _ setting: Setting, of id: String) {
    guard let node = flow[id] else { return }
    var model = setting.value(in: node).objectValue ?? JSONObject()
    model["file"] = .string(FilePaths.short(url, from: folder))
    if model["kind"] == nil, let kind = setting.kinds.first { model["kind"] = .string(kind.value) }
    endTyping()
    set(setting, of: id, to: .object(model))
  }
}
