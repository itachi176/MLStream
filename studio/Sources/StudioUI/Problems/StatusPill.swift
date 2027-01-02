import FlowEngine
import SwiftUI

/// Always there: is the flow ready, and if not, what comes next?
struct StatusPill: View {
  let document: FlowDocument
  @State private var isOpen = false

  var body: some View {
    let issues = document.issues
    let wrong = issues.filter { !$0.isWarning }.count
    Button {
      if let first = issues.first { document.go(to: first) }
      isOpen = !issues.isEmpty
    } label: {
      HStack(spacing: 7) {
        if document.flow.nodes.isEmpty {
          Text("Add a Source to begin")
        } else if issues.isEmpty {
          Image(systemName: "checkmark").foregroundStyle(Look.green)
          Text(
            document.play.isRunning
              ? "Running" : document.isPreview ? "Ready to run" : "Ready to test")
        } else {
          IssueMark(isWarning: wrong == 0)
          Text(
            wrong == 0
              ? "^[\(issues.count) thing](inflect: true) to look at"
              : "^[\(wrong) thing](inflect: true) to fix")
        }
      }
      .font(.system(size: 13, weight: .medium))
      .padding(.horizontal, 4)
    }
    .buttonStyle(QuietButtonStyle())
    .popover(isPresented: $isOpen, arrowEdge: .bottom) { ProblemList(document: document) }
    .accessibilityIdentifier("status")
  }
}

struct ProblemList: View {
  let document: FlowDocument

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 0) {
        ForEach(Array(document.issues.enumerated()), id: \.offset) { _, issue in
          ProblemRow(document: document, issue: issue)
          Divider()
        }
        if document.issues.isEmpty {
          Label("Nothing to fix", systemImage: "checkmark").padding(16)
        }
      }
    }
    .frame(width: 420)
    .frame(maxHeight: 360)
    .fixedSize(horizontal: false, vertical: true)
  }
}

private struct ProblemRow: View {
  let document: FlowDocument
  let issue: Issue

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 10) {
      IssueMark(isWarning: issue.isWarning)
      Button {
        document.go(to: issue)
      } label: {
        VStack(alignment: .leading, spacing: 2) {
          Text(title).font(.system(size: 13, weight: .semibold))
          Text(issue.sentence).font(.system(size: 12)).foregroundStyle(Look.ink2)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .multilineTextAlignment(.leading)
        .contentShape(.rect)
      }
      .buttonStyle(.plain)
      FixButton(document: document, issue: issue)
    }
    .padding(.horizontal, 16)
    .padding(.vertical, 11)
  }

  private var title: String {
    let kind = document.catalog.issues[issue.code]?.title ?? issue.code
    return issue.node.map { "\(document.title(of: $0)): \(kind)" } ?? kind
  }
}
