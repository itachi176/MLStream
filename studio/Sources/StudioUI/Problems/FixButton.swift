import FlowEngine
import SwiftUI

struct FixButton: View {
  let document: FlowDocument
  let issue: Issue

  var body: some View {
    if let fix = issue.fix, let label = document.label(of: fix, for: issue) {
      Button(label) { document.apply(fix, of: issue) }
        .buttonStyle(SmallButtonStyle())
        .accessibilityIdentifier("fix.\(issue.code)")
    }
  }
}

extension Issue {
  /// The engine's words as a sentence.
  var sentence: String {
    let text = text.prefix(1).uppercased() + text.dropFirst()
    return text.hasSuffix(".") || text.hasSuffix("?") || text.hasSuffix("!") ? text : text + "."
  }
}

struct IssueMark: View {
  let isWarning: Bool

  var body: some View {
    Image(systemName: isWarning ? "exclamationmark.triangle" : "exclamationmark.circle.fill")
      .foregroundStyle(isWarning ? Look.orange : Look.red)
      .font(.system(size: 13, weight: .medium))
      .accessibilityLabel(isWarning ? "Warning" : "Problem")
  }
}
