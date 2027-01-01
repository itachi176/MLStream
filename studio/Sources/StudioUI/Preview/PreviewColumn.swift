import FlowEngine
import FlowModel
import SwiftUI

/// At the right: what is wrong, how fast it is, what was saved. Or the settings
/// of a node.
struct PreviewColumn: View {
  let document: FlowDocument

  var body: some View {
    if document.isPanelOpen, let node = document.selected {
      PreviewSettings(document: document, node: node)
    } else {
      ScrollView {
        VStack(spacing: 12) {
          let hasRun = document.play.ended != nil || document.play.isRunning
          if hasRun {
            PlayProblems(document: document)
            SpeedCard(document: document)
          }
          TimesCard(document: document)
          if hasRun, !document.outputNodes.isEmpty { DoneCard(document: document) }
        }
      }
      .scrollIndicators(.never)
    }
  }
}

/// A white box with a name.
struct PreviewCard<Content: View>: View {
  let title: String
  var detail = ""
  @ViewBuilder let content: Content

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack(alignment: .firstTextBaseline) {
        Text(title).font(.system(size: 13, weight: .semibold))
        Spacer()
        Text(detail).font(.system(size: 12)).monospacedDigit().foregroundStyle(Look.ink2)
      }
      content
    }
    .padding(14)
    .frame(maxWidth: .infinity, alignment: .leading)
    .board()
    .accessibilityElement(children: .contain)
    .accessibilityLabel(title)
  }
}

/// The same settings as in Build. What can be used at once is used at once.
private struct PreviewSettings: View {
  let document: FlowDocument
  let node: Node

  var body: some View {
    let type = document.catalog[node.type]
    VStack(spacing: 0) {
      HStack(spacing: 8) {
        IconButton("Back", symbol: "chevron.left") { document.isPanelOpen = false }
          .keyboardShortcut(.cancelAction)
        NodeTile(look: NodeLook.of(type), size: 28)
        Text(type?.title ?? node.type).font(.system(size: 15, weight: .semibold))
        Spacer()
      }
      .padding(.horizontal, 10)
      .frame(height: 50)
      Divider()
      SettingsForm(document: document, node: node, type: type)
        .environment(\.isNarrow, true)
    }
    .board(corner: 14)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Settings of \(type?.title ?? node.type)")
  }
}

/// Each once, with how often it was said. What is over is gone.
private struct PlayProblems: View {
  let document: FlowDocument

  var body: some View {
    let play = document.play
    if case .host(let problem) = play.ended {
      let issue = AppIssue(problem)
      box(isWarning: false, title: issue.title, text: issue.help) {
        Button("Run again") { document.startPlay() }.buttonStyle(SmallButtonStyle())
      }
    }
    ForEach(play.problems.sorted { ($0.issue.source ?? -1) < ($1.issue.source ?? -1) }) { problem in
      let issue = problem.issue
      let kind = document.catalog.issues[issue.code]
      let times = problem.count > 1 ? " (\(problem.count) times)" : ""
      box(
        isWarning: issue.isWarning, title: place(issue) + (kind?.title ?? issue.code) + times,
        text: issue.code == "failed" ? issue.sentence : kind?.help ?? issue.sentence
      ) {
        if issue.fix == .again, !play.isRunning {
          Button("Try again") { document.startPlay() }.buttonStyle(SmallButtonStyle())
        } else if issue.fix != .again {
          FixButton(document: document, issue: issue)
        }
        Button("Copy details") { copy(issue) }.buttonStyle(QuietButtonStyle())
          .font(.system(size: 12))
      }
      .help(issue.sentence)
    }
  }

  private func place(_ issue: Issue) -> String {
    let videos = document.testVideos
    if let source = issue.source, videos.count > 1, videos.indices.contains(source) {
      if case .camera = videos[source].video { return "Camera \(source + 1): " }
      return "Video \(source + 1): "
    }
    return issue.node.map { document.title(of: $0) + ": " } ?? ""
  }

  /// The engine has taken passwords out.
  private func copy(_ issue: Issue) {
    NSPasteboard.general.clearContents()
    NSPasteboard.general.setString(
      "[\(issue.code)] \(issue.node.map { $0 + ": " } ?? "")\(issue.text)", forType: .string)
  }

  private func box(
    isWarning: Bool, title: String, text: String, @ViewBuilder buttons: () -> some View
  ) -> some View {
    HStack(alignment: .firstTextBaseline, spacing: 9) {
      IssueMark(isWarning: isWarning)
      VStack(alignment: .leading, spacing: 3) {
        Text(title).font(.system(size: 13, weight: .semibold))
        Text(text).font(.system(size: 12)).foregroundStyle(Look.ink2)
        HStack(spacing: 4) { buttons() }.padding(.top, 4)
      }
      .fixedSize(horizontal: false, vertical: true)
      Spacer(minLength: 0)
    }
    .padding(14)
    .board()
  }
}

extension EnvironmentValues {
  /// Less room for the names of settings.
  @Entry var isNarrow = false
}
