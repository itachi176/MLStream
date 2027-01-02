import SwiftUI

/// A sample flow is not ready to use: what is left to do, one step after the
/// other. Each can be clicked.
struct StepsBar: View {
  static let height: CGFloat = 44

  let document: FlowDocument

  var body: some View {
    ViewThatFits(in: .horizontal) {
      bar(isShort: false)
      bar(isShort: true)
    }
    // beside the groups of nodes
    .padding(.leading, CanvasState.paletteWidth)
    .padding(.trailing, 24)
  }

  /// Short: only the next step has words.
  private func bar(isShort: Bool) -> some View {
    let steps = document.steps
    let next = document.nextStep
    return HStack(spacing: 6) {
      ForEach(steps) { step in
        if step.id != steps.first?.id {
          Rectangle().fill(Look.wire).frame(width: 12, height: 1)
        }
        StepButton(
          document: document, step: step, isNext: step == next,
          hasWords: !isShort || step == next)
      }
      if next == nil {
        Text("All done. Save it, or change what you like.")
          .font(.system(size: 13)).foregroundStyle(Look.ink2).padding(.horizontal, 6)
      }
      IconButton("Hide the steps", symbol: "xmark") { document.hideSteps() }
    }
    .lineLimit(1)
    .padding(.horizontal, 7)
    .frame(height: Self.height)
    .board(corner: 20)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Steps")
  }
}

private struct StepButton: View {
  let document: FlowDocument
  let step: FlowDocument.Step
  let isNext: Bool
  let hasWords: Bool

  var body: some View {
    Button {
      document.go(to: step)
    } label: {
      HStack(spacing: 7) {
        if step.isDone {
          Image(systemName: "checkmark").foregroundStyle(Look.green)
        } else {
          Text("\(step.id + 1)").monospacedDigit().opacity(isNext ? 0.7 : 1)
        }
        if hasWords { Text(step.say) }
      }
      .fixedSize()
      .font(.system(size: 13, weight: isNext ? .semibold : .medium))
      .foregroundStyle(isNext ? .white : step.isDone ? Look.ink2 : Look.ink)
      .padding(.horizontal, 12)
      .frame(height: 30)
      .background(isNext ? Look.ink : .clear, in: .capsule)
      .contentShape(.capsule)
    }
    .buttonStyle(.plain)
    .help(step.say)
    .accessibilityLabel(
      "Step \(step.id + 1): \(step.say)" + (step.isDone ? ", done" : isNext ? ", next" : "")
    )
    .accessibilityIdentifier("step.\(step.id + 1)")
  }
}
