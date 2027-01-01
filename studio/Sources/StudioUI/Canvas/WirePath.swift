import SwiftUI

/// Out to the right, up or down, and along the row of the next node.
struct WirePath {
  let from: CGPoint
  let to: CGPoint
  private static let stub: CGFloat = 36

  private var corners: [CGPoint] {
    if abs(from.y - to.y) < 1 && to.x >= from.x { return [from, to] }
    if to.x >= from.x + 24 {
      let x = from.x + min(Self.stub, (to.x - from.x) / 2)
      return [from, CGPoint(x: x, y: from.y), CGPoint(x: x, y: to.y), to]
    }
    // back to the left: around between the two rows
    let y = abs(from.y - to.y) < 80 ? max(from.y, to.y) + 56 : (from.y + to.y) / 2
    let right = from.x + 24
    let left = to.x - 24
    return [
      from, CGPoint(x: right, y: from.y), CGPoint(x: right, y: y), CGPoint(x: left, y: y),
      CGPoint(x: left, y: to.y), to,
    ]
  }

  var path: Path {
    let corners = corners
    return Path { path in
      path.move(to: corners[0])
      for i in 1..<corners.count - 1 {
        let (a, b, c) = (corners[i - 1], corners[i], corners[i + 1])
        let radius = min(12, a.distance(to: b) / 2, b.distance(to: c) / 2)
        path.addArc(tangent1End: b, tangent2End: c, radius: radius)
      }
      path.addLine(to: corners[corners.count - 1])
    }
  }

  /// In the middle of the longest piece.
  var middle: CGPoint {
    let pieces = zip(corners, corners.dropFirst())
    let (a, b) = pieces.max { $0.0.distance(to: $0.1) < $1.0.distance(to: $1.1) } ?? (from, to)
    return CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
  }

  func distance(to p: CGPoint) -> CGFloat {
    zip(corners, corners.dropFirst()).map { a, b in
      let length = a.distance(to: b)
      guard length > 0 else { return a.distance(to: p) }
      let t = ((p.x - a.x) * (b.x - a.x) + (p.y - a.y) * (b.y - a.y)) / (length * length)
      let k = min(max(t, 0), 1)
      return CGPoint(x: a.x + (b.x - a.x) * k, y: a.y + (b.y - a.y) * k).distance(to: p)
    }.min() ?? .infinity
  }
}

extension CGPoint {
  func distance(to p: CGPoint) -> CGFloat { hypot(x - p.x, y - p.y) }
}
