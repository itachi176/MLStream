import FlowModel
import SwiftUI

/// Empty: as the engine likes it. What is no number in the range is red and
/// does not count.
struct NumberField: View {
  let value: Double?
  let range: ClosedRange<Double>
  let unit: String?
  var placeholder = "auto"
  let change: (Double?) -> Void
  @State private var text = ""
  @FocusState private var isFocused: Bool

  var body: some View {
    HStack(spacing: 6) {
      TextField(placeholder, text: $text)
        .textFieldStyle(.roundedBorder)
        .frame(width: 90)
        .focused($isFocused)
        .foregroundStyle(isFine ? Look.ink : Look.red)
      if let hint {
        Text(hint)
          .font(.system(size: 12))
          .foregroundStyle(isFine ? Look.ink2 : Look.red)
      }
    }
    .onChange(of: value, initial: true) { if parsed != value || !isFocused { text = said } }
    .onChange(of: text) { if isFine && parsed != value { change(parsed) } }
    .onChange(of: isFocused) { if !isFocused { text = said } }
  }

  private var hint: String? {
    if isFine { return unit }
    return range.upperBound.isFinite
      ? "\(say(range.lowerBound)) to \(say(range.upperBound))" : "a number"
  }
  private var said: String { value.map(say) ?? "" }
  private var parsed: Double? { Double(text.replacing(",", with: ".")) }
  private var isFine: Bool { text.isEmpty || parsed.map(range.contains) ?? false }
  private func say(_ number: Double) -> String { JSONNumber(number).text }
}
