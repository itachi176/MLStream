import FlowEngine
import FlowModel
import SwiftUI

/// Drawn from the catalog, so a new node has its settings at once.
struct SettingsForm: View {
  let document: FlowDocument
  let node: Node
  let type: NodeType?
  @State private var showsMore = false

  var body: some View {
    ScrollViewReader { scroller in
      ScrollView {
        VStack(alignment: .leading, spacing: 12) {
          Text("Settings").font(.system(size: 13, weight: .semibold))
          ForEach(Array(issues.enumerated()), id: \.offset) { _, issue in
            IssueBox(document: document, issue: issue)
          }
          rows(settings.filter { !$0.isMore })
          if settings.contains(where: \.isMore) {
            Button {
              showsMore.toggle()
            } label: {
              Label("More", systemImage: showsMore ? "chevron.down" : "chevron.right")
                .font(.system(size: 12, weight: .medium))
            }
            .buttonStyle(QuietButtonStyle())
            .padding(.leading, -8)
            if showsMore { rows(settings.filter(\.isMore)) }
          }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
      }
      .onChange(of: document.shownSetting, initial: true) { _, key in
        guard let key else { return }
        if settings.contains(where: { $0.key == key && $0.isMore }) { showsMore = true }
        Task { withAnimation { scroller.scrollTo(key, anchor: .center) } }
      }
      .onChange(of: issues.count) {
        // they push the settings down
        guard let key = document.shownSetting else { return }
        Task { withAnimation { scroller.scrollTo(key, anchor: .center) } }
      }
    }
    .id(node.id)
  }

  private var issues: [Issue] {
    let all = document.issues(of: node.id)
    // the canvas says what comes next
    return document.lonelySource == node.id ? all.filter { $0.code != "no-effect" } : all
  }

  private var settings: [Setting] {
    guard let type else { return [] }
    return type.settings.filter { type.uses($0, in: node) }
  }

  private func rows(_ settings: [Setting]) -> some View {
    ForEach(settings) { setting in
      SettingRow(
        document: document, node: node, setting: setting,
        isWrong: issues.contains { $0.setting == setting.key && !$0.isWarning },
        isShown: document.shownSetting == setting.key
      )
      .id(setting.key)
    }
  }
}

/// What is wrong with this node, and the way out.
private struct IssueBox: View {
  let document: FlowDocument
  let issue: Issue
  @Environment(\.isNarrow) private var isNarrow

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 9) {
      IssueMark(isWarning: issue.isWarning)
      VStack(alignment: .leading, spacing: 2) {
        Text(kind?.title ?? issue.code).font(.system(size: 13, weight: .semibold))
        Text([issue.sentence, kind?.help ?? ""].joined(separator: " "))
          .font(.system(size: 12))
          .foregroundStyle(Look.ink2)
        if isNarrow, !isShownBelow {
          FixButton(document: document, issue: issue).padding(.top, 4)
        }
      }
      .fixedSize(horizontal: false, vertical: true)
      Spacer(minLength: isNarrow ? 0 : 8)
      if !isNarrow, !isShownBelow { FixButton(document: document, issue: issue) }
    }
    .padding(12)
    .background(
      (issue.isWarning ? Look.orange : Look.red).opacity(0.06), in: .rect(cornerRadius: 10))
  }

  private var kind: IssueKind? { document.catalog.issues[issue.code] }

  /// "Show me" says nothing new when the setting is in the same panel.
  private var isShownBelow: Bool {
    if case .show = issue.fix { true } else { false }
  }
}
