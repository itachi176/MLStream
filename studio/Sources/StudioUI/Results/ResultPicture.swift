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
    /// Where each row has been; empty for those without an id.
    var ways: [[CGPoint]] = []
    var marks: [Mark] = []
    /// What is written at each box below its name.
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
    let look = BoxLook(width: bounds.width)
    let chosen = scene.chosen.flatMap { c in scene.rows.firstIndex { $0.isSame(c) } }
    let color = { [rows = scene.rows] (i: Int) -> NSColor in
      i == chosen ? BoxLook.chosen : BoxLook.color(of: rows[i].name)
    }
    for mark in scene.marks { draw(mark, look) }
    for (i, way) in scene.ways.enumerated() where i < scene.rows.count {
      look.way(
        way.map { CGPoint(x: $0.x * scale.width, y: $0.y * scale.height) }, color: color(i))
    }
    for (i, row) in scene.rows.enumerated() where i != chosen {
      look.box(frame(row), color: color(i).withAlphaComponent(chosen == nil ? 1 : 0.6))
    }
    if let chosen { look.box(frame(scene.rows[chosen]), color: color(chosen), isChosen: true) }
    labels(first: chosen, color, look)
  }

  /// Big things first. Where it is crowded only the name, or nothing: labels on
  /// top of each other cannot be read.
  private func labels(first: Int?, _ color: (Int) -> NSColor, _ look: BoxLook) {
    let order = scene.rows.indices.sorted {
      if ($0 == first) != ($1 == first) { return $0 == first }
      let (a, b) = (scene.rows[$0].box, scene.rows[$1].box)
      return a.width * a.height > b.width * b.height
    }
    var taken: [CGRect] = []
    for i in order {
      let (row, more) = (scene.rows[i], scene.words.indices.contains(i) ? scene.words[i] : "")
      for words in more.isEmpty ? [""] : [more, ""] {
        let label = BoxLabel(
          row.name, number: row.number, more: words, color: color(i), look: look)
        guard let place = label.place(at: frame(row), in: bounds, taken: taken) else { continue }
        taken.append(place)
        label.draw(in: place)
        break
      }
    }
  }

  private func draw(_ mark: ResultPicture.Mark, _ look: BoxLook) {
    let points = PlaceShape(kind: mark.kind, points: mark.points, count: 0...0).handles.map {
      CGPoint(x: $0.x * bounds.width, y: $0.y * bounds.height)
    }
    look.shape(points, isLine: mark.kind == .line)
  }
}
