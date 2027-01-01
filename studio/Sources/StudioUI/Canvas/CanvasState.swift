import FlowModel
import Foundation
import Observation

/// What the canvas shows and what the pointer does right now. Points of the
/// screen are in the view, places are in the flow.
@MainActor @Observable
final class CanvasState {
  var pan = CGPoint(x: 120, y: 160)
  private(set) var zoom: CGFloat = 1
  /// Nodes are drawn for this zoom. While two fingers move they are only
  /// stretched, and drawn sharp again at the end.
  private(set) var sharpZoom: CGFloat = 1
  @ObservationIgnored private var sharpening: Task<Void, Never>?
  @ObservationIgnored var size = CGSize.zero
  @ObservationIgnored private var hasBeenShown = false
  /// The bar of a test is there.
  @ObservationIgnored var hasBar = false

  /// The steps of a sample flow are below the title.
  @ObservationIgnored var hasSteps = false

  /// Nodes under the pointer and how far they have come. Only they read
  /// `delta`, so only they are drawn again.
  private(set) var moving: Set<String> = []
  private(set) var delta = CGSize.zero

  /// A wire on its way from an output to the pointer.
  var pending: PendingWire? {
    didSet { if pendingTarget != pending?.target { pendingTarget = pending?.target } }
  }
  /// All nodes read this, and it changes less often.
  private(set) var pendingTarget: String?
  /// A wire that takes the node that is held over it.
  var wireUnderNode: Wire?
  /// A node from the list on its way to the canvas.
  var carried: Carried?
  var marquee: CGRect?
  var picker: Picker?

  struct PendingWire: Equatable {
    var from: WireEnd
    var end: CGPoint
    var target: String?
    var makesCircle = false
  }

  struct Carried: Equatable {
    var type: String
    var point: CGPoint
  }

  /// The list of nodes: where, for what, and only one group of it.
  struct Picker: Hashable {
    var point: CGPoint
    var target: NodeTarget?
    var group: String?
  }

  static let zooms: ClosedRange<CGFloat> = 0.25...2
  static let panelHeight: CGFloat = 300
  static let paletteWidth: CGFloat = 96
  private static let headerHeight: CGFloat = 72

  func point(_ place: CGPoint) -> CGPoint {
    CGPoint(x: place.x * zoom + pan.x, y: place.y * zoom + pan.y)
  }

  func place(_ point: CGPoint) -> CGPoint {
    CGPoint(x: (point.x - pan.x) / zoom, y: (point.y - pan.y) / zoom)
  }

  /// The list with its full height stays in the window.
  var pickerOrigin: CGPoint {
    let point = picker?.point ?? .zero
    return CGPoint(
      x: max(min(point.x, size.width - NodePicker.size.width - 12), 12),
      y: max(min(point.y, size.height - NodePicker.size.height - 12), 12))
  }

  // MARK: Moving nodes

  func move(_ ids: Set<String>, by way: CGSize) {
    let snapped = CanvasGrid.snap(CGPoint(x: way.width / zoom, y: way.height / zoom))
    let new = CGSize(width: snapped.x, height: snapped.y)
    if moving != ids { moving = ids }
    if delta != new { delta = new }
  }

  func endMove() -> CGSize {
    defer {
      moving = []
      delta = .zero
      wireUnderNode = nil
    }
    return delta
  }

  // MARK: Looking around

  func scroll(by way: CGSize) {
    pan.x += way.width
    pan.y += way.height
  }

  /// What is under `point` stays there.
  func zoom(by factor: CGFloat, at point: CGPoint) {
    let new = min(max(zoom * factor, Self.zooms.lowerBound), Self.zooms.upperBound)
    let fixed = place(point)
    zoom = new
    pan = CGPoint(x: point.x - fixed.x * new, y: point.y - fixed.y * new)
    sharpening?.cancel()
    sharpening = Task {
      try? await Task.sleep(for: .milliseconds(120))
      if !Task.isCancelled { sharpZoom = zoom }
    }
  }

  var middle: CGPoint { CGPoint(x: size.width / 2, y: size.height / 2) }

  /// The part that no palette, title or panel covers.
  private func free(panelIsOpen: Bool) -> CGRect {
    let top = Self.headerHeight + (hasSteps ? StepsBar.height + 10 : 0)
    return CGRect(
      x: Self.paletteWidth, y: top, width: size.width - Self.paletteWidth - 24,
      height: size.height - top - (panelIsOpen ? Self.panelHeight + 16 : 24)
        - (hasBar ? TestBar.height + 10 : 0))
  }

  func showAll(_ flow: Flow, panelIsOpen: Bool, atLeast least: CGFloat = zooms.lowerBound) {
    let all = flow.places.values.reduce(CGRect.null) {
      $0.union(CGRect(origin: $1, size: CanvasGrid.node))
    }
    let free = free(panelIsOpen: panelIsOpen)
    guard !all.isNull, free.width > 0, free.height > 0 else { return }
    let fit = min((free.width - 40) / all.width, (free.height - 40) / all.height, 1)
    zoom = max(fit, least)
    sharpZoom = zoom
    // too long to read as a whole: begin at the left
    let x = fit < least ? free.minX + 24 - all.minX * zoom : free.midX - all.midX * zoom
    pan = CGPoint(x: x, y: free.midY - all.midY * zoom)
  }

  /// The first time the size is known.
  func appear(_ flow: Flow, size: CGSize) {
    self.size = size
    guard !hasBeenShown, size.width > 0 else { return }
    hasBeenShown = true
    // where it can stay when the panel opens
    showAll(flow, panelIsOpen: true, atLeast: 0.7)
  }

  /// Move only as far as needed.
  func reveal(_ id: String, in flow: Flow, panelIsOpen: Bool) {
    guard let place = flow.places[id], size.width > 0 else { return }
    let free = free(panelIsOpen: panelIsOpen).insetBy(dx: 24, dy: 16)
    let node = CGRect(
      origin: point(place),
      size: CGSize(width: CanvasGrid.node.width * zoom, height: CanvasGrid.node.height * zoom))
    if node.minX < free.minX { pan.x += free.minX - node.minX }
    if node.maxX > free.maxX { pan.x += free.maxX - node.maxX }
    if node.maxY > free.maxY { pan.y += free.maxY - node.maxY }
    if node.minY < free.minY { pan.y += free.minY - node.minY }
  }
}
