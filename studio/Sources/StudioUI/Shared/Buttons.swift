import SwiftUI

/// A symbol with a name that shows on hover and is read by VoiceOver.
struct IconButton: View {
  let name: String
  let symbol: String
  let action: () -> Void

  init(_ name: String, symbol: String, action: @escaping () -> Void) {
    self.name = name
    self.symbol = symbol
    self.action = action
  }

  var body: some View {
    Button(name, systemImage: symbol, action: action)
      .labelStyle(.iconOnly)
      .font(.system(size: 14, weight: .medium))
      .buttonStyle(QuietButtonStyle(width: 30))
      .help(name)
  }
}

/// No border, grey under the pointer.
struct QuietButtonStyle: ButtonStyle {
  var width: CGFloat?
  @State private var isHovered = false
  @Environment(\.isEnabled) private var isEnabled

  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .padding(.horizontal, width == nil ? 8 : 0)
      .frame(width: width, height: 28)
      .foregroundStyle(isEnabled ? Look.ink : Look.ink2.opacity(0.4))
      .background(
        Look.ink.opacity(configuration.isPressed ? 0.12 : isHovered && isEnabled ? 0.06 : 0),
        in: .rect(cornerRadius: 7)
      )
      .contentShape(.rect)
      .onHover { isHovered = $0 }
  }
}

/// A border: for repairs and other small actions.
struct SmallButtonStyle: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(.system(size: 12, weight: .medium))
      .foregroundStyle(Look.ink)
      .lineLimit(1)
      .padding(.horizontal, 10)
      .frame(height: 26)
      .background(configuration.isPressed ? Look.soft : Look.panel, in: .rect(cornerRadius: 7))
      .overlay { RoundedRectangle(cornerRadius: 7).strokeBorder(Look.edge) }
      .contentShape(.rect)
  }
}

/// Dashed: one more of what is above.
struct AddButtonStyle: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(.system(size: 12, weight: .medium))
      .foregroundStyle(Look.ink)
      .padding(.horizontal, 10)
      .frame(height: 26)
      .background(configuration.isPressed ? Look.soft : .clear, in: .rect(cornerRadius: 7))
      .overlay {
        RoundedRectangle(cornerRadius: 7)
          .strokeBorder(Look.edge, style: StrokeStyle(lineWidth: 1, dash: [3, 3]))
      }
      .contentShape(.rect)
  }
}

/// Black: the one thing to do next.
struct MainButtonStyle: ButtonStyle {
  var width: CGFloat?
  var corners = RectangleCornerRadii(
    topLeading: 8, bottomLeading: 8, bottomTrailing: 8, topTrailing: 8)
  @Environment(\.isEnabled) private var isEnabled

  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(.system(size: 13, weight: .semibold))
      .foregroundStyle(.white)
      .padding(.horizontal, width == nil ? 16 : 0)
      .frame(width: width, height: 30)
      .background(
        Look.ink.opacity(!isEnabled ? 0.3 : configuration.isPressed ? 0.8 : 1),
        in: .rect(cornerRadii: corners))
  }
}
