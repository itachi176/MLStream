import FlowModel
import SwiftUI

/// All wires.
struct WiresView: View {
  let document: FlowDocument

  var body: some View {
    WireLayers(wires: wires).allowsHitTesting(false).accessibilityHidden(true)
  }

  private var wires: WireLayers.Wires {
    let canvas = document.canvas
    let geometry = CanvasGeometry(
      flow: document.flow, catalog: document.catalog, moving: canvas.moving, delta: canvas.delta)
    let (selected, under) = (document.selectedWire, canvas.wireUnderNode)
    let off = Set(geometry.flow.nodes.filter(\.isOff).map(\.id))
    let view = CGAffineTransform(translationX: canvas.pan.x, y: canvas.pan.y)
      .scaledBy(x: canvas.zoom, y: canvas.zoom)
    var wires = WireLayers.Wires(width: max(1.5 * canvas.zoom, 1))

    for wire in geometry.flow.wires {
      let path = geometry.path(wire).path.applying(view)
      if wire == selected || wire == under {
        wires.strong.addPath(path)
      } else if off.contains(wire.from.node) || off.contains(wire.to) {
        wires.off.addPath(path)
      } else if document.isTaken(wire) == true {
        wires.taken.addPath(path)
      } else {
        wires.plain.addPath(path)
      }
    }
    if let pending = canvas.pending {
      let from = geometry.output(pending.from).applying(view)
      let to = pending.target.map { geometry.input($0).applying(view) } ?? pending.end
      wires.pending = WirePath(from: from, to: pending.makesCircle ? pending.end : to).path
      wires.isRefused = pending.makesCircle
      wires.isLoose = pending.makesCircle || pending.target == nil
    }
    return wires
  }
}

/// Shape layers: a SwiftUI Canvas needs several milliseconds for each drawing,
/// too many while a node is dragged.
private struct WireLayers: NSViewRepresentable {
  struct Wires: Equatable {
    var width: CGFloat
    var plain = Path()
    var off = Path()
    /// The shown image of a test went here.
    var taken = Path()
    var strong = Path()
    var pending = Path()
    var isRefused = false
    var isLoose = false
  }

  let wires: Wires

  func makeNSView(context: Context) -> LayersView { LayersView() }
  func updateNSView(_ view: LayersView, context: Context) { view.show(wires) }

  final class LayersView: NSView {
    private let plain = CAShapeLayer()
    private let off = CAShapeLayer()
    private let taken = CAShapeLayer()
    private let strong = CAShapeLayer()
    private let pending = CAShapeLayer()

    override init(frame: NSRect) {
      super.init(frame: frame)
      wantsLayer = true
      for shape in [off, plain, taken, strong, pending] {
        shape.fillColor = nil
        layer?.addSublayer(shape)
      }
      plain.strokeColor = NSColor(Look.wire).cgColor
      off.strokeColor = NSColor(Look.wire.opacity(0.5)).cgColor
      taken.strokeColor = NSColor(Look.ink.opacity(0.75)).cgColor
      strong.strokeColor = NSColor(Look.ink).cgColor
    }

    required init?(coder: NSCoder) { fatalError("not from a nib") }

    override var isFlipped: Bool { true }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewDidChangeBackingProperties() {
      for shape in [off, plain, taken, strong, pending] {
        shape.contentsScale = window?.backingScaleFactor ?? 2
      }
    }

    func show(_ wires: Wires) {
      CATransaction.begin()
      CATransaction.setDisableActions(true)
      plain.path = wires.plain.cgPath
      plain.lineWidth = wires.width
      off.path = wires.off.cgPath
      off.lineWidth = wires.width
      taken.path = wires.taken.cgPath
      taken.lineWidth = wires.width
      strong.path = wires.strong.cgPath
      strong.lineWidth = wires.width * 1.7
      pending.path = wires.pending.cgPath
      pending.lineWidth = wires.width * 1.3
      pending.strokeColor = NSColor(wires.isRefused ? Look.red : Look.ink).cgColor
      pending.lineDashPattern = wires.isLoose ? [5, 4] : nil
      CATransaction.commit()
    }
  }
}
