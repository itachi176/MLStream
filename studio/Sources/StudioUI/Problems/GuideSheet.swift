import AppKit
import FlowEngine
import SwiftUI

/// A guide and the issue that it solves.
struct ShownGuide {
  let guide: Guide
  let issue: Issue
}

/// What to do outside of the app. It sees by itself when that is done.
struct GuideSheet: ViewModifier {
  let document: FlowDocument

  func body(content: Content) -> some View {
    // read here, so that SwiftUI sees when it changes
    let shown = document.guide
    content.sheet(
      isPresented: Binding(get: { shown != nil }) { if !$0 { document.guide = nil } }
    ) {
      if let shown {
        GuideView(
          shown: shown, isSolved: document.isSolved(shown.issue), look: document.look,
          close: { document.guide = nil })
      }
    }
  }
}

extension FlowDocument {
  func isSolved(_ issue: Issue) -> Bool {
    !issues.contains { $0.code == issue.code && $0.node == issue.node }
  }
}

private struct GuideView: View {
  let shown: ShownGuide
  let isSolved: Bool
  let look: () -> Void
  let close: () -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      VStack(alignment: .leading, spacing: 5) {
        Text(shown.guide.title).font(.system(size: 20, weight: .semibold))
        Text(shown.guide.say).font(.system(size: 13)).foregroundStyle(Look.ink2)
      }
      ForEach(Array(shown.guide.steps.enumerated()), id: \.offset) { i, step in
        HStack(alignment: .firstTextBaseline, spacing: 10) {
          Text("\(i + 1)").font(.system(size: 13, weight: .semibold)).foregroundStyle(Look.ink2)
            .frame(width: 12, alignment: .leading)
          VStack(alignment: .leading, spacing: 8) {
            Text(step.say).font(.system(size: 13)).fixedSize(horizontal: false, vertical: true)
            if let run = step.run { CommandLine(text: run) }
          }
        }
      }
      HStack(spacing: 10) {
        if isSolved {
          Label("Done. It is on this Mac now.", systemImage: "checkmark.circle.fill")
            .font(.system(size: 13, weight: .medium)).foregroundStyle(Look.green)
        }
        Spacer()
        if !isSolved, shown.guide.steps.contains(where: { $0.run != nil }) {
          Button("Open Terminal", action: Terminal.open).buttonStyle(SmallButtonStyle())
        }
        Button(isSolved ? "Go On" : "Close", action: close)
          .buttonStyle(MainButtonStyle())
          .keyboardShortcut(.cancelAction)
      }
    }
    .fixedSize(horizontal: false, vertical: true)
    .padding(24)
    .frame(width: 560)
    .foregroundStyle(Look.ink)
    .background(Look.panel)
    .task(id: isSolved) {
      while !isSolved, !Task.isCancelled {
        try? await Task.sleep(for: .seconds(3))
        look()
      }
    }
  }
}

/// A command for Terminal, to copy.
struct CommandLine: View {
  let text: String
  @State private var isCopied = false

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 10) {
      Text(text)
        .font(.system(size: 12, design: .monospaced))
        .textSelection(.enabled)
        .lineLimit(nil)
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
      Button(isCopied ? "Copied" : "Copy") {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
        isCopied = true
      }
      .buttonStyle(SmallButtonStyle())
    }
    .padding(.leading, 12)
    .padding(.trailing, 5)
    .padding(.vertical, 5)
    .background(Look.ground, in: .rect(cornerRadius: 9))
  }
}

@MainActor enum Terminal {
  static func open() {
    if let app = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.apple.Terminal") {
      NSWorkspace.shared.openApplication(at: app, configuration: .init())
    }
  }
}
