import FlowEngine
import SwiftUI

/// Goes through the images of a test. All nodes show the same one.
struct TimeSlider: View {
  let test: TestRun

  var body: some View {
    HStack(spacing: 8) {
      IconButton("Image before", symbol: "chevron.left") { test.step(-1) }
        .disabled(test.current == 0)
      Slider(value: place, in: 0...Double(max(test.images.count - 1, 1)))
        .controlSize(.small)
        .disabled(test.images.count < 2)
        .accessibilityLabel("Image")
        .accessibilityValue("\(test.current + 1) of \(test.images.count)")
      IconButton("Next image", symbol: "chevron.right") { test.step(1) }
        .disabled(test.current >= test.images.count - 1)
      Text(said)
        .font(.system(size: 12).monospacedDigit())
        .foregroundStyle(Look.ink2)
        .frame(width: 118, alignment: .leading)
    }
  }

  private var place: Binding<Double> {
    Binding(get: { Double(test.current) }) { new in
      let image = Int(new.rounded())
      if image != test.current { test.current = image }
    }
  }

  private var said: String {
    let time = test.image?.time.map { $0.plain(2) + " s, " }
    return (time ?? "") + "\(test.current + 1) of \(test.images.count)"
  }
}
