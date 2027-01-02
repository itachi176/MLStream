import FlowEngine
import FlowModel
import SwiftUI

/// Where dots and wires are, in flow coordinates.
@MainActor
struct CanvasGeometry {
  let flow: Flow
  let catalog: Catalog
  var moving: Set<String> = []
  var delta = CGSize.zero

  func frame(_ id: String) -> CGRect {
    var origin = flow.places[id] ?? .zero
    if moving.contains(id) {
      origin.x += delta.width
      origin.y += delta.height
    }
    return CGRect(origin: origin, size: CanvasGrid.node)
  }

  func input(_ id: String) -> CGPoint {
    let frame = frame(id)
    return CGPoint(x: frame.minX, y: frame.midY)
  }

  func output(_ end: WireEnd) -> CGPoint {
    let frame = frame(end.node)
    let ports = flow[end.node].flatMap { catalog[$0.type]?.ports } ?? []
    return CGPoint(
      x: frame.maxX, y: frame.midY + Self.shift(port: end.port, of: ports))
  }

  /// Two outputs lie above each other.
  static func shift(port: String?, of ports: [String]) -> CGFloat {
    guard ports.count > 1, let i = port.flatMap(ports.firstIndex) else { return 0 }
    return (CGFloat(i) - CGFloat(ports.count - 1) / 2) * 26
  }

  func path(_ wire: Wire) -> WirePath { WirePath(from: output(wire.from), to: input(wire.to)) }

  /// The node at a place; the one drawn last is on top.
  func node(at place: CGPoint) -> String? {
    flow.nodes.last { frame($0.id).insetBy(dx: -8, dy: -4).contains(place) }?.id
  }

  func wire(at place: CGPoint, within distance: CGFloat) -> Wire? {
    flow.wires
      .map { ($0, path($0).distance(to: place)) }
      .filter { $0.1 <= distance }
      .min { $0.1 < $1.1 }?.0
  }

  /// A node that can go into a wire, if it lies on one.
  func wireUnder(_ id: String) -> Wire? {
    guard let node = flow[id], flow.wires(into: id).isEmpty, flow.wires(outOf: id).isEmpty,
      let type = catalog[node.type], !type.isOutput, type.group != "Source"
    else { return nil }
    let frame = frame(id)
    return wire(at: CGPoint(x: frame.midX, y: frame.midY), within: CanvasGrid.node.height / 2)
  }
}
