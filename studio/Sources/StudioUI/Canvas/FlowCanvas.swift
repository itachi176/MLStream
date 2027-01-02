import FlowModel
import SwiftUI

/// Nodes and wires. The view around it gives the coordinate space, because
/// nodes are dragged in from the palette too. Reads nothing that changes while a node is dragged.
public struct FlowCanvas: View {
  nonisolated static let space = "canvas"
  let document: FlowDocument
  @FocusState private var isFocused: Bool

  public init(document: FlowDocument) { self.document = document }

  public var body: some View {
    ZStack(alignment: .topLeading) {
      Look.ground
        .contentShape(.rect)
        .gesture(ground)
      WiresView(document: document)
      NodesLayer(document: document)
      CanvasOverlays(document: document)
    }
    .background {
      ScrollCatcher(
        scroll: { document.canvas.scroll(by: $0) },
        zoom: { document.canvas.zoom(by: $0, at: $1) })
    }
    .clipped()
    .onGeometryChange(for: CGSize.self) { $0.size } action: {
      document.canvas.appear(document.flow, size: $0)
    }
    .focusable()
    .focusEffectDisabled()
    .focused($isFocused)
    .onAppear { isFocused = true }
    .onChange(of: document.selection) { if document.canvas.picker == nil { isFocused = true } }
    .onChange(of: document.canvas.picker) {
      // after its field is gone, which has the focus now
      if document.canvas.picker == nil { Task { isFocused = true } }
    }
    .modifier(CanvasKeys(document: document))
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Flow")
  }

  /// A click chooses a wire or nothing, a drag all that it touches.
  private var ground: some Gesture {
    DragGesture(minimumDistance: 0, coordinateSpace: .named(Self.space))
      .onChanged { value in
        let (a, b) = (value.startLocation, value.location)
        if document.canvas.marquee == nil && a.distance(to: b) < 4 { return }
        document.select(
          in: CGRect(
            x: min(a.x, b.x), y: min(a.y, b.y), width: abs(a.x - b.x), height: abs(a.y - b.y)))
      }
      .onEnded { value in
        isFocused = true
        if document.canvas.marquee == nil {
          document.click(at: value.location)
        } else {
          document.canvas.marquee = nil
        }
      }
  }
}

/// Moves all nodes as one, without looking at any of them.
private struct NodesLayer: View {
  let document: FlowDocument

  var body: some View {
    let canvas = document.canvas
    NodesStack(document: document)
      .scaleEffect(canvas.zoom / canvas.sharpZoom, anchor: .topLeading)
      .offset(x: canvas.pan.x, y: canvas.pan.y)
  }
}

private struct NodesStack: View {
  let document: FlowDocument

  var body: some View {
    CornerLayout {
      ForEach(document.flow.nodes) { node in
        NodeSlot(document: document, node: node, place: document.flow.places[node.id] ?? .zero)
      }
    }
  }
}

/// All in the top left corner; nodes bring their own offset. A ZStack would
/// measure and align all of them when one changes.
private struct CornerLayout: Layout {
  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    proposal.replacingUnspecifiedDimensions()
  }

  func placeSubviews(
    in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()
  ) {
    for view in subviews { view.place(at: bounds.origin, proposal: .unspecified) }
  }

  func explicitAlignment(
    of guide: HorizontalAlignment, in bounds: CGRect, proposal: ProposedViewSize,
    subviews: Subviews, cache: inout ()
  ) -> CGFloat? { nil }

  func explicitAlignment(
    of guide: VerticalAlignment, in bounds: CGRect, proposal: ProposedViewSize,
    subviews: Subviews, cache: inout ()
  ) -> CGFloat? { nil }
}

/// What comes and goes above the nodes.
private struct CanvasOverlays: View {
  let document: FlowDocument

  var body: some View {
    let canvas = document.canvas
    if let marquee = canvas.marquee {
      Rectangle()
        .fill(Look.ink.opacity(0.04))
        .strokeBorder(Look.ink.opacity(0.35))
        .frame(width: marquee.width, height: marquee.height)
        .offset(x: marquee.minX, y: marquee.minY)
        .allowsHitTesting(false)
    }
    if let first = document.lonelySource, canvas.picker == nil {
      let dot = canvas.point(document.geometry.output(WireEnd(first)))
      Button("Add what comes next") { document.openPicker(after: first) }
        .buttonStyle(MainButtonStyle())
        .offset(x: dot.x + 18, y: dot.y - 15)
    }
    if let wire = document.selectedWire {
      let middle = canvas.point(document.geometry.path(wire).middle)
      Button("Delete this wire", systemImage: "xmark") { document.deleteSelection() }
        .labelStyle(.iconOnly)
        .font(.system(size: 9, weight: .bold))
        .foregroundStyle(.white)
        .frame(width: 20, height: 20)
        .background(Look.ink, in: .circle)
        .buttonStyle(.plain)
        .help("Delete this wire")
        .offset(x: middle.x - 10, y: middle.y - 10)
    }
  }
}

/// The list of nodes and the one that is dragged out of it: above all else.
struct PickerLayer: View {
  let document: FlowDocument

  var body: some View {
    let canvas = document.canvas
    if let picker = canvas.picker {
      NodePicker(document: document, picker: picker)
        .id(picker)
        .opacity(canvas.carried == nil ? 1 : 0)
        .offset(x: canvas.pickerOrigin.x, y: canvas.pickerOrigin.y)
    }
    if let carried = canvas.carried, let type = document.catalog[carried.type] {
      NodeCard(type: type, title: type.title, line: type.say, state: .fine, zoom: canvas.zoom)
        .opacity(0.85)
        .offset(
          x: carried.point.x - CanvasGrid.node.width * canvas.zoom / 2,
          y: carried.point.y - CanvasGrid.node.height * canvas.zoom / 2)
        .allowsHitTesting(false)
    }
  }
}
