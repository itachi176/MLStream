import CoreGraphics

/// Nodes from left to right, each behind those that lead to it.
extension Flow {
  /// Gives a place to the nodes that have none.
  public mutating func placeNewNodes() {
    let missing = nodes.filter { places[$0.id] == nil }
    if missing.count == nodes.count {
      arrange()
      return
    }
    for id in inOrder where places[id] == nil {
      let before = wires(into: id).compactMap { places[$0.from.node] }
      let p =
        before.max { $0.x < $1.x }.map { CGPoint(x: $0.x + CanvasGrid.column, y: $0.y) } ?? .zero
      places[id] = freePlace(near: p)
    }
  }

  /// All of them anew. A wire that skips columns runs along the row of the node
  /// that it leads to, so that row must be free on the way.
  public mutating func arrange() {
    var column: [String: Int] = [:]
    var row: [String: Int] = [:]
    var taken: Set<[Int]> = []

    for id in inOrder {
      let before = wires(into: id).map(\.from.node).filter { column[$0] != nil }
      let c = (before.compactMap { column[$0] }.max() ?? -1) + 1
      let first = before.compactMap { column[$0] }.min() ?? c
      var r = before.max { column[$0]! < column[$1]! }.flatMap { row[$0] } ?? 0
      let isFree = { (r: Int) in
        (min(first + 1, c)...c).allSatisfy { !taken.contains([$0, r]) }
      }
      while !isFree(r) { r += 1 }
      column[id] = c
      row[id] = r
      for k in min(first + 1, c)...c { taken.insert([k, r]) }
      places[id] = CGPoint(x: CGFloat(c) * CanvasGrid.column, y: CGFloat(r) * CanvasGrid.row)
    }
  }
}
