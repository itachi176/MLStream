import FlowEngine
import FlowModel
import SwiftUI

/// Symbol, name, main setting and a mark. Sizes are multiplied, not scaled, so
/// that text is sharp at every zoom.
struct NodeCard: View {
  enum State: Equatable { case fine, warning, wrong }

  let type: NodeType?
  let title: String
  let line: String
  let state: State
  var isOff = false
  var isSelected = false
  /// The shown image of a test did not come here.
  var isPassedBy = false
  var zoom: CGFloat = 1

  var body: some View {
    HStack(spacing: 10 * zoom) {
      NodeTile(look: NodeLook.of(type), size: 36 * zoom)
        .saturation(isOff || isPassedBy ? 0 : 1)
        .opacity(isPassedBy ? 0.6 : 1)
      VStack(alignment: .leading, spacing: 1 * zoom) {
        Text(title)
          .font(.system(size: 13 * zoom, weight: .semibold))
          .foregroundStyle(Look.ink)
        Text(isOff ? "Off" : line)
          .font(.system(size: 12 * zoom))
          .foregroundStyle(Look.ink2)
      }
      .lineLimit(1)
      Spacer(minLength: 0)
      mark.font(.system(size: 12 * zoom, weight: .semibold))
    }
    .opacity(isOff ? 0.55 : 1)
    .padding(.leading, 12 * zoom)
    .padding(.trailing, 18 * zoom)
    .frame(width: CanvasGrid.node.width * zoom, height: CanvasGrid.node.height * zoom)
    .background(Look.panel, in: shape)
    .overlay {
      shape.strokeBorder(
        isSelected ? Look.ink : state == .wrong ? Look.red.opacity(0.55) : Look.hair,
        style: StrokeStyle(
          lineWidth: isSelected ? 2 : 1, dash: isOff && !isSelected ? [4, 3] : []))
    }
    .shadow(color: .black.opacity(isSelected ? 0.10 : 0.03), radius: isSelected ? 8 : 2, y: 2)
  }

  private var shape: RoundedRectangle { RoundedRectangle(cornerRadius: 13 * zoom) }

  @ViewBuilder private var mark: some View {
    if !isOff, !(isPassedBy && state == .fine) {
      switch state {
      case .fine: Image(systemName: "checkmark").foregroundStyle(Look.green)
      case .warning: Image(systemName: "exclamationmark.triangle").foregroundStyle(Look.orange)
      case .wrong: Image(systemName: "exclamationmark.circle.fill").foregroundStyle(Look.red)
      }
    }
  }
}
