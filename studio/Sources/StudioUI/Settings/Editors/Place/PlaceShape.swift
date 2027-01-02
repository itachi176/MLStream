import CoreGraphics

/// A line, an area or a box on a picture, and how a mouse changes it. All
/// points are from 0 to 1.
struct PlaceShape: Equatable {
  enum Kind { case line, area, box }

  /// What the mouse has hold of.
  enum Grip: Equatable {
    case point(Int)
    /// Between a point and the next one: a new point of an area.
    case middle(Int)
    case all
  }

  let kind: Kind
  var points: [CGPoint]
  /// How many points there may be.
  let count: ClosedRange<Int>

  /// Where the handles are. A box is two corners, but has four.
  var handles: [CGPoint] {
    guard kind == .box, points.count == 2 else { return points }
    let (a, b) = (points[0], points[1])
    return [a, CGPoint(x: b.x, y: a.y), b, CGPoint(x: a.x, y: b.y)]
  }

  /// Small dots that become points.
  var middles: [CGPoint] {
    guard kind == .area, points.count < count.upperBound else { return [] }
    return points.indices.map { i in
      let (a, b) = (points[i], points[(i + 1) % points.count])
      return CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
    }
  }

  var canRemove: Bool { kind == .area && points.count > count.lowerBound }

  /// `at` in points of a picture that is this big.
  func grip(at place: CGPoint, in size: CGSize) -> Grip? {
    let near = { (points: [CGPoint], reach: CGFloat) -> Int? in
      points.indices
        .map {
          ($0, hypot(points[$0].x * size.width - place.x, points[$0].y * size.height - place.y))
        }
        .filter { $0.1 <= reach }
        .min { $0.1 < $1.1 }?.0
    }
    if let i = near(handles, 12) { return .point(i) }
    if let i = near(middles, 9) { return .middle(i) }
    return isOn(place, in: size) ? .all : nil
  }

  private func isOn(_ place: CGPoint, in size: CGSize) -> Bool {
    let path = CGMutablePath()
    path.addLines(between: handles.map { CGPoint(x: $0.x * size.width, y: $0.y * size.height) })
    if kind == .line {
      return path.copy(strokingWithWidth: 14, lineCap: .round, lineJoin: .round, miterLimit: 1)
        .contains(place)
    }
    path.closeSubpath()
    return path.contains(place)
  }

  /// The shape when `grip` of this one goes this far.
  func moved(_ grip: Grip, by delta: CGSize) -> PlaceShape {
    var new = self
    let move = { (p: CGPoint) in
      CGPoint(x: min(max(p.x + delta.width, 0), 1), y: min(max(p.y + delta.height, 0), 1))
    }
    switch grip {
    case .point(let i) where kind == .box && points.count == 2:
      let to = move(handles[i])
      if i == 0 || i == 3 { new.points[0].x = to.x } else { new.points[1].x = to.x }
      if i < 2 { new.points[0].y = to.y } else { new.points[1].y = to.y }
    case .point(let i) where points.indices.contains(i): new.points[i] = move(points[i])
    case .middle(let i) where middles.indices.contains(i):
      new.points.insert(move(middles[i]), at: i + 1)
    case .all:
      // not out of the picture, and not out of shape
      let (x, y) = (points.map(\.x), points.map(\.y))
      let dx = min(max(delta.width, -(x.min() ?? 0)), 1 - (x.max() ?? 1))
      let dy = min(max(delta.height, -(y.min() ?? 0)), 1 - (y.max() ?? 1))
      new.points = points.map { CGPoint(x: $0.x + dx, y: $0.y + dy) }
    default: break
    }
    return new
  }

  func removing(_ i: Int) -> PlaceShape {
    guard canRemove, points.indices.contains(i) else { return self }
    var new = self
    new.points.remove(at: i)
    return new
  }

  /// A new box from corner to corner.
  func drawn(from a: CGPoint, to b: CGPoint) -> PlaceShape {
    let inside = { (v: CGFloat) in min(max(v, 0), 1) }
    var new = self
    new.points = [
      CGPoint(x: inside(min(a.x, b.x)), y: inside(min(a.y, b.y))),
      CGPoint(x: inside(max(a.x, b.x)), y: inside(max(a.y, b.y))),
    ]
    return new
  }

  /// To begin with, when there is none.
  static func start(_ kind: Kind) -> [CGPoint] {
    switch kind {
    case .line: [CGPoint(x: 0.1, y: 0.5), CGPoint(x: 0.9, y: 0.5)]
    case .box: [CGPoint(x: 0.25, y: 0.25), CGPoint(x: 0.75, y: 0.75)]
    case .area:
      [
        CGPoint(x: 0.25, y: 0.25), CGPoint(x: 0.75, y: 0.25), CGPoint(x: 0.75, y: 0.75),
        CGPoint(x: 0.25, y: 0.75),
      ]
    }
  }
}
