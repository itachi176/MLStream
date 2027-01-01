import FlowModel
import SwiftUI

/// Empty: as the engine likes it. What is no number in the range is red and
/// does not count.
struct NumberField: View {
  let value: Double?
  let range: ClosedRange<Double>
  let unit: String?
  let change: (Double?) -> Void
  @State private var text = ""
  @FocusState private var isFocused: Bool

  var body: some View {
    HStack(spacing: 6) {
      TextField("auto", text: $text)
        .textFieldStyle(.roundedBorder)
        .frame(width: 90)
        .focused($isFocused)
        .foregroundStyle(isFine ? Look.ink : Look.red)
      Text(isFine ? unit ?? "" : "\(say(range.lowerBound)) to \(say(range.upperBound))")
        .font(.system(size: 12))
        .foregroundStyle(isFine ? Look.ink2 : Look.red)
    }
    .onChange(of: value, initial: true) { if parsed != value || !isFocused { text = said } }
    .onChange(of: text) { if isFine && parsed != value { change(parsed) } }
    .onChange(of: isFocused) { if !isFocused { text = said } }
  }

  private var said: String { value.map(say) ?? "" }
  private var parsed: Double? { Double(text.replacing(",", with: ".")) }
  private var isFine: Bool { text.isEmpty || parsed.map(range.contains) ?? false }
  private func say(_ number: Double) -> String { JSONNumber(number).text }
}
