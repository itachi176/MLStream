import SwiftUI

/// Colours of the app. Strong colours are kept for what nodes find.
enum Look {
  static let ink = Color(hex: 0x15181D)
  static let ink2 = Color(hex: 0x565E69)
  static let ground = Color(hex: 0xF5F6F8)
  static let panel = Color.white
  static let hair = Color(hex: 0xE4E7EB)
  static let soft = Color(hex: 0xECEFF3)
  /// Around fields and small buttons.
  static let edge = Color(hex: 0xCDD2D9)
  /// Lines and areas on a picture.
  static let shape = Color(hex: 0x6A4CE2)
  static let wire = Color(hex: 0xA9B0BA)
  static let red = Color(hex: 0xC22029)
  static let orange = Color(hex: 0xA65B00)
  static let green = Color(hex: 0x1E7F55)

  static let corner: CGFloat = 12
}

extension Color {
  init(hex: UInt32) {
    self.init(
      .sRGB, red: Double(hex >> 16 & 0xFF) / 255, green: Double(hex >> 8 & 0xFF) / 255,
      blue: Double(hex & 0xFF) / 255)
  }
}

extension View {
  /// A white box that lies on the ground.
  func board(corner: CGFloat = Look.corner) -> some View {
    background(Look.panel, in: .rect(cornerRadius: corner))
      .overlay { RoundedRectangle(cornerRadius: corner).strokeBorder(Look.hair) }
  }

  /// The same, above everything else.
  func floating(corner: CGFloat = Look.corner) -> some View {
    background {
      RoundedRectangle(cornerRadius: corner).fill(Look.panel)
        .shadow(color: .black.opacity(0.12), radius: 16, y: 6)
    }
    .overlay { RoundedRectangle(cornerRadius: corner).strokeBorder(Look.hair) }
  }
}
