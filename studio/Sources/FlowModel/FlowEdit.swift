import CoreGraphics

/// Everything that the user can change. Each is one step to undo.
extension Flow {
  /// "detect", "detect2", ...
  public func freeID(for type: String) -> String {
    let taken = Set(nodes.map(\.id))
    var id = type
    var n = 2
    while taken.contains(id) {
      id = "\(type)\(n)"
      n += 1
    }
    return id
  }

  /// At a place of its own; returns its id.
  @discardableResult
  public mutating func add(_ type: String, at place: CGPoint) -> String {
    let id = freeID(for: type)
    nodes.append(Node(id: id, type: type))
    places[id] = freePlace(near: place)
    return id
  }

  /// A new node to the right of `end`, wired to it.
  @discardableResult
  public mutating func add(_ type: String, after end: WireEnd) -> String {
    let from = places[end.node] ?? .zero
    let id = add(type, at: CGPoint(x: from.x + CanvasGrid.column, y: from.y))
    connect(Wire(from: end, to: id))
    return id
  }

  /// What went into `next` goes through a new node first.
  @discardableResult
  public mutating func add(_ type: String, before next: String, port: String? = nil) -> String {
    let before = wires(into: next)
    let place = places[next] ?? .zero
    makeRoom(at: next)
    let id = add(type, at: place)
    for i in wires.indices where wires[i].to == next { wires[i].to = id }
    wires.append(Wire(from: WireEnd(id, port: port), to: next))
    moveNode(id, behind: before.last?.from.node)
    return id
  }

  /// Into the middle of a wire.
  @discardableResult
  public mutating func add(_ type: String, on wire: Wire, port: String? = nil) -> String {
    guard wires.contains(wire) else { return add(type, after: wire.from) }
    let place = CGPoint(
      x: (places[wire.from.node] ?? .zero).x + CanvasGrid.column, y: (places[wire.to] ?? .zero).y)
    if (places[wire.to] ?? .zero).x < place.x + CanvasGrid.column { makeRoom(at: wire.to) }
    let id = add(type, at: place)
    insert(id, on: wire, port: port)
    return id
  }

  /// A node that has no wires yet goes into the middle of one.
  public mutating func insert(_ id: String, on wire: Wire, port: String? = nil) {
    guard let i = wires.firstIndex(of: wire), self[id] != nil else { return }
    wires[i].to = id
    wires.insert(Wire(from: WireEnd(id, port: port), to: wire.to), at: i + 1)
    moveNode(id, behind: wire.from.node)
  }

  /// The order in the file is the order of the engine where wires leave it open.
  private mutating func moveNode(_ id: String, behind other: String?) {
    guard let other, let from = nodes.firstIndex(where: { $0.id == id }) else { return }
    let node = nodes.remove(at: from)
    let to = nodes.firstIndex { $0.id == other }.map { $0 + 1 } ?? nodes.endIndex
    nodes.insert(node, at: to)
  }

  /// Shift a node and all behind it by one column.
  private mutating func makeRoom(at id: String) {
    for node in nodes where leads(from: id, to: node.id) {
      places[node.id]?.x += CanvasGrid.column
    }
  }

  @discardableResult
  public mutating func connect(_ wire: Wire) -> Bool {
    if wires.contains(wire) || self[wire.from.node] == nil || self[wire.to] == nil
      || makesCircle(wire)
    {
      return false
    }
    wires.append(wire)
    return true
  }

  public mutating func disconnect(_ wire: Wire) { wires.removeAll { $0 == wire } }

  /// The nodes before and after the removed ones are wired to each other.
  public mutating func remove(_ ids: Set<String>) {
    for id in nodes.map(\.id) where ids.contains(id) {
      let before = wires(into: id).map(\.from)
      let after = wires(outOf: id).map(\.to)
      wires.removeAll { $0.to == id || $0.from.node == id }
      nodes.removeAll { $0.id == id }
      places[id] = nil
      for from in before { for to in after { connect(Wire(from: from, to: to)) } }
    }
  }

  public mutating func move(_ ids: Set<String>, by delta: CGSize) {
    for id in ids {
      guard let p = places[id] else { continue }
      places[id] = CanvasGrid.snap(CGPoint(x: p.x + delta.width, y: p.y + delta.height))
    }
  }

  /// nil: back to the default.
  public mutating func set(_ key: String, of id: String, to value: JSONValue?) {
    self[id]?.settings[key] = value
  }

  // MARK: Copies

  /// Some nodes and the wires between them, to paste.
  public func part(_ ids: Set<String>) -> Flow {
    var part = Flow(
      nodes: nodes.filter { ids.contains($0.id) },
      wires: wires.filter { ids.contains($0.from.node) && ids.contains($0.to) })
    part.places = places.filter { ids.contains($0.key) }
    return part
  }

  /// Returns the new ids.
  @discardableResult
  public mutating func paste(_ part: Flow) -> Set<String> {
    var names: [String: String] = [:]
    for node in part.nodes {
      let id = self[node.id] == nil ? node.id : freeID(for: node.type)
      names[node.id] = id
      nodes.append(node.copy(id: id))
      let p = part.places[node.id] ?? .zero
      places[id] = CGPoint(x: p.x + CanvasGrid.step * 4, y: p.y + CanvasGrid.step * 4)
    }
    for wire in part.wires {
      guard let from = names[wire.from.node], let to = names[wire.to] else { continue }
      connect(Wire(from: WireEnd(from, port: wire.from.port), to: to))
    }
    // settings that name another node of the part ("on" of Read text)
    for id in names.values {
      guard var node = self[id] else { continue }
      if let on = node.settings["on"]?.stringValue, let new = names[on] {
        node.settings["on"] = .string(new)
        self[id] = node
      }
    }
    return Set(names.values)
  }
}
