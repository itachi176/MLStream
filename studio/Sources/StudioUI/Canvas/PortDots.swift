import FlowModel
import SwiftUI

struct InputDot: View {
  static let size: CGFloat = 9
  let isTarget: Bool
  let zoom: CGFloat

  var body: some View {
    Circle()
      .fill(isTarget ? Look.ink : Look.panel)
      .strokeBorder(isTarget ? Look.ink : Color(hex: 0x8B939E), lineWidth: 1.5 * zoom)
      .frame(width: Self.size * zoom, height: Self.size * zoom)
      .scaleEffect(isTarget ? 1.4 : 1)
      .allowsHitTesting(false)
  }
}

/// Drag to connect, click to add a node behind.
struct OutputDots: View {
  let document: FlowDocument
  let id: String
  let ports: [String]
  let isSelected: Bool
  let zoom: CGFloat

  var body: some View {
    ZStack {
      if ports.isEmpty {
        dot(nil)
      } else {
        ForEach(ports, id: \.self) { port in
          dot(port)
            .offset(y: CanvasGeometry.shift(port: port, of: ports) * zoom)
        }
      }
    }
    .offset(x: OutputDot.target / 2 * zoom)
  }

  private func dot(_ port: String?) -> some View {
    OutputDot(
      document: document, end: WireEnd(id, port: port), isSelected: isSelected, zoom: zoom)
  }
}

struct OutputDot: View {
  /// Larger than the dot, to be easy to hit.
  static let target: CGFloat = 24

  let document: FlowDocument
  let end: WireEnd
  let isSelected: Bool
  let zoom: CGFloat
  @State private var isHovered = false

  var body: some View {
    let isBig = isSelected || isHovered
    let count = document.count(at: end)
    let size = (isBig ? 20 : InputDot.size) * zoom
    Circle()
      .fill(isBig ? Look.ink : Look.panel)
      .strokeBorder(isBig ? Look.ink : Color(hex: 0x8B939E), lineWidth: 1.5 * zoom)
      .overlay {
        if isBig {
          Image(systemName: "plus")
            .font(.system(size: 10 * zoom, weight: .bold))
            .foregroundStyle(.white)
        }
      }
      .frame(width: size, height: size)
      .frame(width: Self.target * zoom, height: Self.target * zoom)
      .overlay(alignment: .leading) {
        if let text = count?.text ?? end.port {
          let isUp = end.port == nil || end.port == document.firstPort(of: end.node)
          Text(text)
            .font(
              .system(
                size: 11 * zoom, weight: count.map { !$0.isEmpty } ?? true ? .medium : .regular)
            )
            .foregroundStyle(Look.ink2)
            .opacity(document.test.isOld && end.port == nil ? 0.45 : 1)
            .fixedSize()
            .offset(
              x: (isBig || end.port != nil ? 25 : 18) * zoom, y: isUp ? -10 * zoom : 10 * zoom)
        }
      }
      .contentShape(.circle)
      .onHover { isHovered = $0 }
      .highPriorityGesture(drag)
      .help("Click to add a node, drag to connect")
      .accessibilityHidden(true)
  }

  private var drag: some Gesture {
    DragGesture(minimumDistance: 0, coordinateSpace: .named(FlowCanvas.space))
      .onChanged { value in
        let way = hypot(value.translation.width, value.translation.height)
        if document.canvas.pending == nil && way < 4 { return }
        document.dragWire(from: end, to: value.location)
      }
      .onEnded { value in
        if document.canvas.pending == nil {
          document.openPicker(after: end)
        } else {
          document.dropWire(at: value.location)
        }
      }
  }
}
