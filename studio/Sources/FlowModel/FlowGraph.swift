/// Questions about the wires.
extension Flow {
  public func wires(into id: String) -> [Wire] { wires.filter { $0.to == id } }
  public func wires(outOf id: String) -> [Wire] { wires.filter { $0.from.node == id } }

  /// Is there a way along the wires?
  public func leads(from a: String, to b: String) -> Bool {
    var seen: Set<String> = [a]
    var todo = [a]
    while let id = todo.popLast() {
      if id == b { return true }
      for wire in wires(outOf: id) where seen.insert(wire.to).inserted { todo.append(wire.to) }
    }
    return false
  }

  /// A wire that would close a circle can never run.
  public func makesCircle(_ wire: Wire) -> Bool { leads(from: wire.to, to: wire.from.node) }

  /// Every node after those that lead to it, else as in the file. Nodes of a
  /// circle come last.
  public var inOrder: [String] {
    var left = nodes.map(\.id)
    let known = Set(left)
    var done: [String] = []
    while !left.isEmpty {
      let waiting = Set(left)
      let i =
        left.firstIndex { id in
          !wires.contains {
            $0.to == id && $0.from.node != id && waiting.contains($0.from.node)
              && known.contains($0.from.node)
          }
        } ?? 0
      done.append(left.remove(at: i))
    }
    return done
  }
}
