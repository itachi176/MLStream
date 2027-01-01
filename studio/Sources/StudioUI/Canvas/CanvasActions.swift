import FlowEngine
import FlowModel
import Foundation

/// What the pointer does on the canvas. Points are those of the view.
extension FlowDocument {
  var geometry: CanvasGeometry { CanvasGeometry(flow: flow, catalog: catalog) }

  func firstPort(of id: String) -> String? { flow[id].flatMap { catalog[$0.type]?.firstPort } }

  // MARK: Wires

  func dragWire(from end: WireEnd, to point: CGPoint) {
    canvas.picker = nil
    var pending = CanvasState.PendingWire(from: end, end: point)
    if let id = geometry.node(at: canvas.place(point)), id != end.node,
      flow[id].flatMap({ catalog[$0.type]?.group }) != "Source"
    {
      pending.target = id
      pending.makesCircle = flow.makesCircle(Wire(from: end, to: id))
    }
    if canvas.pending != pending { canvas.pending = pending }
  }

  /// On a node: connect. On nothing: which node should be there?
  func dropWire(at point: CGPoint) {
    dragWire(from: canvas.pending?.from ?? WireEnd(""), to: point)
    guard let pending = canvas.pending else { return }
    canvas.pending = nil
    if let target = pending.target {
      connect(Wire(from: pending.from, to: target))
    } else if geometry.node(at: canvas.place(point)) == nil {
      canvas.picker = .init(point: point, target: .after(pending.from))
    }
  }

  // MARK: The list of nodes

  /// Only a Source is there, so it is not clear how to go on.
  var lonelySource: String? {
    guard flow.nodes.count == 1, let node = flow.nodes.first,
      catalog[node.type]?.group == "Source"
    else { return nil }
    return node.id
  }

  func openPicker(after id: String) { openPicker(after: WireEnd(id, port: firstPort(of: id))) }

  func openPicker(after end: WireEnd) {
    selection = [end.node]
    let dot = canvas.point(geometry.output(end))
    canvas.picker = .init(point: CGPoint(x: dot.x + 20, y: dot.y - 20), target: .after(end))
  }

  func pick(_ type: NodeType) {
    guard let picker = canvas.picker else { return }
    canvas.picker = nil
    if let target = picker.target {
      add(type.type, target)
    } else {
      // the first one leaves room for the others at its right
      let isFirst = flow.nodes.isEmpty
      add(type.type, near: canvas.place(isFirst ? CGPoint(x: 140, y: 200) : canvas.middle))
    }
  }

  func carry(_ type: NodeType, to point: CGPoint) {
    canvas.carried = .init(type: type.type, point: point)
    let wire =
      type.isOutput || type.group == "Source"
      ? nil : geometry.wire(at: canvas.place(point), within: CanvasGrid.node.height / 2)
    if canvas.wireUnderNode != wire { canvas.wireUnderNode = wire }
  }

  func dropCarried() {
    guard let carried = canvas.carried else { return }
    let wire = canvas.wireUnderNode
    canvas.carried = nil
    canvas.wireUnderNode = nil
    canvas.picker = nil
    if let wire { return add(carried.type, .on(wire)) }
    let place = canvas.place(carried.point)
    add(
      carried.type,
      .free(
        CGPoint(x: place.x - CanvasGrid.node.width / 2, y: place.y - CanvasGrid.node.height / 2)))
  }

  // MARK: The ground

  func click(at point: CGPoint) {
    canvas.picker = nil
    selection = []
    isPanelOpen = false
    note = nil
    selectedWire = geometry.wire(at: canvas.place(point), within: 8 / canvas.zoom)
  }

  func select(in marquee: CGRect) {
    canvas.marquee = marquee
    let (a, b) = (
      canvas.place(marquee.origin), canvas.place(CGPoint(x: marquee.maxX, y: marquee.maxY))
    )
    let area = CGRect(x: a.x, y: a.y, width: b.x - a.x, height: b.y - a.y)
    let ids = Set(flow.nodes.map(\.id).filter { geometry.frame($0).intersects(area) })
    if ids != selection { selection = ids }
  }

  // MARK: Keys

  func selectNext(_ step: Int) {
    let order = flow.inOrder
    guard !order.isEmpty else { return }
    let now = selection.first.flatMap(order.firstIndex)
    let next = now.map { ($0 + step + order.count) % order.count } ?? (step > 0 ? 0 : order.count - 1)
    select(order[next])
  }

  enum Direction { case left, right, up, down }

  /// The nearest node on that side.
  func selectNeighbour(_ direction: Direction) {
    guard let id = selection.first, let from = flow.places[id] else { return selectNext(1) }
    let best = flow.nodes.compactMap { node -> (String, CGFloat)? in
      guard node.id != id, let p = flow.places[node.id] else { return nil }
      let (dx, dy) = (p.x - from.x, p.y - from.y)
      let (along, aside) =
        switch direction {
        case .left: (-dx, dy)
        case .right: (dx, dy)
        case .up: (-dy, dx)
        case .down: (dy, dx)
        }
      return along > 0 ? (node.id, along + 2 * abs(aside)) : nil
    }.min { $0.1 < $1.1 }
    if let best { select(best.0) }
  }

  private func select(_ id: String) {
    selection = [id]
    canvas.reveal(id, in: flow, panelIsOpen: isPanelOpen)
  }

  /// With the keyboard: one step of the grid. Many steps are one to undo.
  func nudge(_ direction: Direction) {
    let step = CanvasGrid.step
    let way =
      switch direction {
      case .left: CGSize(width: -step, height: 0)
      case .right: CGSize(width: step, height: 0)
      case .up: CGSize(width: 0, height: -step)
      case .down: CGSize(width: 0, height: step)
      }
    move(selection, by: way, key: "nudge \(selection.sorted())")
  }
}
