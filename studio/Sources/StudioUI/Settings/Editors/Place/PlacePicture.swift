import SwiftUI

/// A picture of the video with the shape on it, to drag.
struct PlacePicture: View {
  let image: CGImage?
  /// Width by height.
  let ratio: CGFloat
  /// nil: none yet.
  let shape: PlaceShape?
  let empty: PlaceShape
  let change: (PlaceShape) -> Void
  let end: () -> Void

  @State private var hold: (grip: PlaceShape.Grip?, shape: PlaceShape)?
  @State private var lastClick: (point: Int, time: Date)?

  var body: some View {
    GeometryReader { proxy in
      let size = proxy.size
      ZStack {
        if let image {
          Image(decorative: image, scale: 1).resizable()
        } else {
          Look.soft
        }
        if let shape {
          ShapeView(shape: shape, size: size)
        } else if empty.kind == .box {
          Text("Drag to draw a box")
            .font(.system(size: 13, weight: .medium))
            .foregroundStyle(.white)
            .padding(.horizontal, 12)
            .frame(height: 30)
            .background(.black.opacity(0.6), in: .capsule)
        }
      }
      .contentShape(.rect)
      .gesture(drag(size))
    }
    .aspectRatio(ratio, contentMode: .fit)
    .clipShape(.rect(cornerRadius: 8))
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("Picture of the video")
    .accessibilityValue(said)
  }

  private func drag(_ size: CGSize) -> some Gesture {
    DragGesture(minimumDistance: 0)
      .onChanged { value in
        if hold == nil {
          hold = (shape?.grip(at: value.startLocation, in: size), shape ?? empty)
        }
        guard let hold, hypot(value.translation.width, value.translation.height) >= 2 else {
          return
        }
        if let grip = hold.grip {
          change(
            hold.shape.moved(
              grip,
              by: CGSize(
                width: value.translation.width / size.width,
                height: value.translation.height / size.height)))
        } else if hold.shape.kind == .box {
          change(
            hold.shape.drawn(from: unit(value.startLocation, size), to: unit(value.location, size)))
        }
      }
      .onEnded { value in
        if hypot(value.translation.width, value.translation.height) < 2 { click() }
        hold = nil
        end()
      }
  }

  /// A small dot becomes a point; two clicks take a point away.
  private func click() {
    guard let hold else { return }
    switch hold.grip {
    case .middle: change(hold.shape.moved(hold.grip!, by: .zero))
    case .point(let i):
      if let lastClick, lastClick.point == i,
        -lastClick.time.timeIntervalSinceNow < NSEvent.doubleClickInterval
      {
        change(hold.shape.removing(i))
        self.lastClick = nil
      } else {
        lastClick = (i, .now)
      }
    default: break
    }
  }

  private func unit(_ p: CGPoint, _ size: CGSize) -> CGPoint {
    CGPoint(x: p.x / size.width, y: p.y / size.height)
  }

  private var said: String {
    guard let shape else { return "nothing drawn" }
    return shape.points.map { "\(Int($0.x * 100))%, \(Int($0.y * 100))%" }.joined(separator: "; ")
  }
}

/// Lines with a light edge, to be seen on any picture.
private struct ShapeView: View {
  let shape: PlaceShape
  let size: CGSize

  var body: some View {
    let points = shape.handles.map(place)
    let path = Path { path in
      path.addLines(points)
      if shape.kind != .line { path.closeSubpath() }
    }
    ZStack {
      if shape.kind != .line { path.fill(Look.shape.opacity(0.22)) }
      path.stroke(.white.opacity(0.8), style: StrokeStyle(lineWidth: 3.5, lineJoin: .round))
      path.stroke(Look.shape, style: StrokeStyle(lineWidth: 1.5, lineJoin: .round))
      if shape.kind == .line, points.count == 2 { WayIn(a: points[0], b: points[1]) }
      ForEach(Array(shape.middles.map(place).enumerated()), id: \.offset) { _, p in
        Circle().fill(.white).overlay { Circle().strokeBorder(Look.shape, lineWidth: 1.5) }
          .frame(width: 8, height: 8).position(p)
      }
      ForEach(Array(points.enumerated()), id: \.offset) { _, p in
        Circle().fill(Look.shape).overlay { Circle().strokeBorder(.white, lineWidth: 2) }
          .frame(width: 14, height: 14).position(p)
      }
    }
    .allowsHitTesting(false)
  }

  private func place(_ p: CGPoint) -> CGPoint { CGPoint(x: p.x * size.width, y: p.y * size.height) }
}

/// Which way is "in": from the left of a line to its right, seen from its
/// first point.
private struct WayIn: View {
  let a: CGPoint
  let b: CGPoint

  var body: some View {
    let length = max(hypot(b.x - a.x, b.y - a.y), 1)
    let way = CGVector(dx: -(b.y - a.y) / length, dy: (b.x - a.x) / length)
    let middle = CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
    HStack(spacing: 3) {
      Text("in")
      Image(systemName: "arrow.right").rotationEffect(.radians(atan2(way.dy, way.dx)))
    }
    .font(.system(size: 11, weight: .bold))
    .foregroundStyle(.white)
    .padding(.horizontal, 7)
    .frame(height: 20)
    .background(Look.shape, in: .capsule)
    .position(x: middle.x + way.dx * 24, y: middle.y + way.dy * 20)
  }
}
