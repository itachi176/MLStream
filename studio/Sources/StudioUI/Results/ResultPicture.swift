import AppKit
import FlowEngine
import SwiftUI

/// A picture of the video with what a node found. Drawn by AppKit, because it
/// changes with each step of the slider.
struct ResultPicture: NSViewRepresentable {
  /// Lines and areas of the flow, from 0 to 1.
  struct Mark: Equatable {
    let kind: PlaceShape.Kind
    let points: [CGPoint]
  }

  struct Scene: Equatable {
    var picture: CGImage?
    /// Of the video.
    var size: CGSize
    var rows: [Row] = []
    var chosen: Row?
    var ways: [[CGPoint]] = []
    var marks: [Mark] = []
    /// What is written at a box besides its name.
    var words: [String] = []
  }

  let scene: Scene
  let choose: (Row?) -> Void

  func makeNSView(context: Context) -> PictureView { PictureView() }

  func updateNSView(_ view: PictureView, context: Context) {
    view.choose = choose
    view.show(scene)
  }

  func sizeThatFits(_ proposal: ProposedViewSize, nsView: PictureView, context: Context) -> CGSize?
  {
    let room = proposal.replacingUnspecifiedDimensions(by: CGSize(width: 320, height: 180))
    let scale = min(room.width / max(scene.size.width, 1), room.height / max(scene.size.height, 1))
    return CGSize(width: scene.size.width * scale, height: scene.size.height * scale)
  }
}

final class PictureView: NSView {
  var choose: (Row?) -> Void = { _ in }
  private let boxes = BoxesView()

  init() {
    super.init(frame: .zero)
    wantsLayer = true
    layer?.cornerRadius = 8
    layer?.masksToBounds = true
    layer?.backgroundColor = NSColor(Look.soft).cgColor
    layer?.contentsGravity = .resize
    boxes.autoresizingMask = [.width, .height]
    addSubview(boxes)
    setAccessibilityElement(true)
    setAccessibilityRole(.image)
  }

  required init?(coder: NSCoder) { fatalError("not from a file") }

  override var isFlipped: Bool { true }
  override var wantsUpdateLayer: Bool { true }

  func show(_ scene: ResultPicture.Scene) {
    guard scene != boxes.scene else { return }
    if scene.picture !== boxes.scene.picture {
      CATransaction.begin()
      CATransaction.setDisableActions(true)
      layer?.contents = scene.picture
      CATransaction.commit()
    }
    boxes.scene = scene
    boxes.needsDisplay = true
    setAccessibilityLabel(
      "Image with "
        + (scene.rows.isEmpty ? "no boxes" : scene.rows.map(\.title).joined(separator: ", "))
    )
  }

  override func mouseDown(with event: NSEvent) {
    choose(boxes.row(at: convert(event.locationInWindow, from: nil)))
  }
}

/// Above the picture.
private final class BoxesView: NSView {
  var scene = ResultPicture.Scene(size: .zero)

  private static let blue = NSColor(Color(hex: 0x2479E0))
  private static let orange = NSColor(Color(hex: 0xF2641A))
  private static let violet = NSColor(Look.shape)

  override var isFlipped: Bool { true }
  override func hitTest(_ point: NSPoint) -> NSView? { nil }

  private var scale: CGSize {
    CGSize(
      width: bounds.width / max(scene.size.width, 1),
      height: bounds.height / max(scene.size.height, 1))
  }

  private func frame(_ row: Row) -> CGRect {
    CGRect(
      x: row.box.minX * scale.width, y: row.box.minY * scale.height,
      width: row.box.width * scale.width, height: row.box.height * scale.height)
  }

  /// The smallest one at this point: it lies inside the others.
  func row(at point: CGPoint) -> Row? {
    scene.rows.filter { frame($0).insetBy(dx: -3, dy: -3).contains(point) }
      .min { $0.box.width * $0.box.height < $1.box.width * $1.box.height }
  }

  override func draw(_ dirty: NSRect) {
    scene.marks.forEach(draw)
    for way in scene.ways { draw(way) }
    let chosen = scene.chosen.flatMap { c in scene.rows.firstIndex { $0.isSame(c) } }
    for (i, row) in scene.rows.enumerated() where i != chosen {
      box(frame(row), width: 2, color: Self.blue.withAlphaComponent(chosen == nil ? 1 : 0.5))
    }
    if let chosen { box(frame(scene.rows[chosen]), width: 3.5, color: Self.orange) }
    labels(first: chosen)
  }

  private func box(_ rect: CGRect, width: CGFloat, color: NSColor) {
    color.setStroke()
    let path = NSBezierPath(rect: rect)
    path.lineWidth = width
    path.stroke()
  }

  /// Big things first; one that would lie on another is left out.
  private func labels(first: Int?) {
    let order = scene.rows.indices.sorted {
      if ($0 == first) != ($1 == first) { return $0 == first }
      let (a, b) = (scene.rows[$0].box, scene.rows[$1].box)
      return a.width * a.height > b.width * b.height
    }
    var taken: [CGRect] = []
    for i in order {
      let words = scene.words.indices.contains(i) ? scene.words[i] : ""
      let text = NSAttributedString(
        string: words,
        attributes: [
          .font: NSFont.systemFont(ofSize: 10, weight: .semibold),
          .foregroundColor: NSColor(Look.ink),
        ])
      let (size, box) = (text.size(), frame(scene.rows[i]))
      var place = CGRect(
        x: box.minX - 1, y: box.minY - size.height - 4, width: size.width + 8,
        height: size.height + 2)
      if place.minY < 0 { place.origin.y = box.minY + 2 }
      place.origin.x = max(min(place.minX, bounds.width - place.width), 0)
      guard !words.isEmpty, !taken.contains(where: { $0.intersects(place) }) else { continue }
      taken.append(place)
      NSColor.white.withAlphaComponent(0.92).setFill()
      NSBezierPath(roundedRect: place, xRadius: 3, yRadius: 3).fill()
      text.draw(at: CGPoint(x: place.minX + 4, y: place.minY + 1))
    }
  }

  private func draw(_ way: [CGPoint]) {
    guard let last = way.last else { return }
    let place = { (p: CGPoint) in CGPoint(x: p.x * self.scale.width, y: p.y * self.scale.height) }
    let path = NSBezierPath()
    path.move(to: place(way[0]))
    way.dropFirst().forEach { path.line(to: place($0)) }
    path.lineWidth = 2
    path.lineJoinStyle = .round
    path.lineCapStyle = .round
    Self.orange.setStroke()
    path.stroke()
    let end = place(last)
    Self.orange.setFill()
    NSBezierPath(ovalIn: CGRect(x: end.x - 3, y: end.y - 3, width: 6, height: 6)).fill()
  }

  private func draw(_ mark: ResultPicture.Mark) {
    let points = PlaceShape(kind: mark.kind, points: mark.points, count: 0...0).handles.map {
      CGPoint(x: $0.x * bounds.width, y: $0.y * bounds.height)
    }
    guard let first = points.first else { return }
    let path = NSBezierPath()
    path.move(to: first)
    points.dropFirst().forEach { path.line(to: $0) }
    if mark.kind != .line { path.close() }
    Self.violet.withAlphaComponent(0.2).setFill()
    if mark.kind != .line { path.fill() }
    path.lineJoinStyle = .round
    for (color, width) in [(NSColor.white.withAlphaComponent(0.8), 4.5), (Self.violet, 2.5)] {
      color.setStroke()
      path.lineWidth = width
      path.stroke()
    }
    if mark.kind == .line, points.count == 2 { way(in: points[0], points[1]) }
  }

  /// An arrow to the side that is "in": the right one, seen from the start.
  private func way(in a: CGPoint, _ b: CGPoint) {
    let length = max(hypot(b.x - a.x, b.y - a.y), 1)
    let (x, y) = (-(b.y - a.y) / length, (b.x - a.x) / length)
    let middle = CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
    let path = NSBezierPath()
    path.move(to: CGPoint(x: middle.x + x * 14, y: middle.y + y * 14))
    path.line(to: CGPoint(x: middle.x + y * 7, y: middle.y - x * 7))
    path.line(to: CGPoint(x: middle.x - y * 7, y: middle.y + x * 7))
    path.close()
    Self.violet.setFill()
    path.fill()
  }
}
