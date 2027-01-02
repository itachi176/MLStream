import FlowEngine
import FlowModel
import SwiftUI

/// Above the panel, after or during a test: which image, and what to look at.
struct TestBar: View {
  static let height: CGFloat = 44

  let document: FlowDocument

  var body: some View {
    let test = document.test
    HStack(spacing: 12) {
      if test.isRunning {
        ProgressView().controlSize(.small)
        Text(progress).font(.system(size: 13)).monospacedDigit()
        Spacer()
      } else {
        if !test.images.isEmpty {
          TimeSlider(test: test).frame(minWidth: 300, maxWidth: 560)
          Divider().frame(height: 20)
        }
        message
        Spacer(minLength: 0)
        IconButton("Close results", symbol: "xmark") { document.closeTest() }
      }
    }
    .foregroundStyle(Look.ink)
    .padding(.leading, test.images.isEmpty || test.isRunning ? 16 : 8)
    .padding(.trailing, 8)
    .frame(height: Self.height)
    .floating(corner: 12)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Results of the test")
  }

  private var progress: String {
    switch document.test.state {
    case .running(0): "Getting ready"
    case .running(let n): n == 1 ? "1 image" : "\(n) images"
    default: "Stopping"
    }
  }

  /// The most important thing, and only that.
  @ViewBuilder private var message: some View {
    let test = document.test
    if test.isOld {
      line(nil, "Old result", "The flow has changed since this test.")
      Button("Test again") { document.startTest() }.buttonStyle(SmallButtonStyle())
    } else if let problem = test.problem {
      line(false, problem.title, problem.help)
      Button("Try again") { document.startTest() }.buttonStyle(SmallButtonStyle())
    } else if let issue = test.issues.first(where: { !$0.isWarning }) ?? test.left {
      let kind = document.catalog.issues[issue.code]?.title ?? issue.code
      let place = issue.node.map { document.title(of: $0) + ": " } ?? ""
      Button {
        document.go(to: issue)
      } label: {
        line(
          false, place + kind,
          issue == test.left && !test.images.isEmpty
            ? "All before it was tested." : issue.sentence)
      }
      .buttonStyle(.plain)
      FixButton(document: document, issue: issue)
    } else if let said = test.explanations.first {
      Button {
        document.choose(said.node, setting: said.setting)
      } label: {
        line(true, document.title(of: said.node) + ": " + said.text, said.help)
      }
      .buttonStyle(.plain)
    } else if let warning = test.issues.first {
      line(true, warning.sentence, "")
    } else if test.images.isEmpty {
      line(nil, "Stopped", "No image was tested.")
    } else {
      HStack(spacing: 6) {
        Image(systemName: "checkmark").foregroundStyle(Look.green)
          .font(.system(size: 12, weight: .medium))
        Text(test.images.count == 1 ? "1 image tested" : "\(test.images.count) images tested")
          .font(.system(size: 13, weight: .semibold))
      }
      if document.selected == nil {
        Text("Click a node to see its input and output.")
          .font(.system(size: 12)).foregroundStyle(Look.ink2).lineLimit(1)
      }
    }
  }

  /// isWarning nil: neither good nor bad.
  private func line(_ isWarning: Bool?, _ title: String, _ detail: String) -> some View {
    HStack(spacing: 8) {
      if let isWarning { IssueMark(isWarning: isWarning) }
      Text(title).font(.system(size: 13, weight: .semibold)).layoutPriority(1)
      Text(detail).font(.system(size: 12)).foregroundStyle(Look.ink2)
    }
    .lineLimit(1)
    .contentShape(.rect)
    .help("\(title) \(detail)")
  }
}
