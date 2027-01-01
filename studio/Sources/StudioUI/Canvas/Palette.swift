import FlowEngine
import SwiftUI

/// The groups of nodes, at the left.
struct Palette: View {
  let document: FlowDocument

  var body: some View {
    VStack(spacing: 4) {
      ForEach(groups, id: \.self) { group in
        Button {
          toggle(group)
        } label: {
          VStack(spacing: 5) {
            Image(systemName: NodeLook.group(group).symbol)
              .font(.system(size: 16, weight: .medium))
              .frame(height: 20)
            Text(group).font(.system(size: 12, weight: .medium))
          }
          .foregroundStyle(Look.ink)
          .frame(width: 60, height: 52)
          .background(
            document.canvas.picker?.group == group ? Look.soft : .clear,
            in: .rect(cornerRadius: 9))
          .contentShape(.rect)
        }
        .buttonStyle(.plain)
        .onGeometryChange(for: CGPoint.self) {
          let frame = $0.frame(in: .named(FlowCanvas.space))
          return CGPoint(x: frame.maxX, y: frame.minY)
        } action: {
          corners[group] = $0
        }
        .accessibilityLabel("Add a node: \(group)")
      }
    }
    .padding(4)
    .board(corner: 14)
  }

  @State private var corners: [String: CGPoint] = [:]

  /// A flow has one Source, so that group shows only as long as it is missing.
  private var groups: [String] {
    let hasSource = document.flow.nodes.contains { document.catalog[$0.type]?.group == "Source" }
    return document.catalog.groups.map(\.name).filter { $0 != "Source" || !hasSource }
  }

  private func toggle(_ group: String) {
    let isOpen = document.canvas.picker?.group == group
    let corner = corners[group] ?? .zero
    document.canvas.picker =
      isOpen ? nil : .init(point: CGPoint(x: corner.x + 14, y: corner.y - 4), group: group)
  }
}
