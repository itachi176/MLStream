import FlowEngine
import FlowModel
import SwiftUI

/// The running flow: its picture, and next to it what it does.
struct PreviewView: View {
  static let columnWidth: CGFloat = 372

  let document: FlowDocument

  var body: some View {
    VStack(spacing: 14) {
      FlowHeader(document: document)
      HStack(alignment: .top, spacing: 14) {
        PreviewStage(document: document)
          .frame(maxWidth: .infinity, maxHeight: .infinity)
        PreviewColumn(document: document)
          .frame(width: Self.columnWidth)
      }
      .padding(.horizontal, 16)
      .padding(.bottom, 16)
    }
    .background(Look.ground)
    .foregroundStyle(Look.ink)
  }
}

/// The picture, or what to do to get one.
private struct PreviewStage: View {
  let document: FlowDocument

  var body: some View {
    let play = document.play
    ZStack {
      RoundedRectangle(cornerRadius: 14).fill(Look.soft)
      if play.state == .idle, play.ended == nil {
        PreviewStart(document: document)
      } else {
        PlayPicture(screen: play.screen)
          .accessibilityLabel("Live picture")
          .accessibilityAddTraits(.isImage)
        if document.play.told.map(hasNoScreen) == true {
          NoScreen(document: document)
        } else if play.state == .starting {
          VStack(spacing: 12) {
            ProgressView()
            Text("Getting ready").font(.system(size: 15, weight: .semibold))
            Text("A model that is new on this Mac can take a minute.")
              .font(.system(size: 13)).foregroundStyle(Look.ink2)
          }
        } else if play.state == .running, !play.screen.hasPicture,
          !play.stats.images.contains(where: { $0 > 0 })
        {
          Text("Waiting for the first image").font(.system(size: 13)).foregroundStyle(Look.ink2)
        }
      }
    }
    .clipShape(.rect(cornerRadius: 14))
    .overlay(alignment: .bottom) {
      if play.needsRestart, play.state == .running {
        HStack(spacing: 12) {
          Text("Restart to use this change.").font(.system(size: 13, weight: .medium))
          Button("Restart") { document.restartPlay() }
            .buttonStyle(SmallButtonStyle())
            .accessibilityIdentifier("restart")
        }
        .padding(.leading, 16)
        .padding(.trailing, 9)
        .frame(height: 44)
        .floating(corner: 12)
        .padding(14)
      }
    }
  }

  private func hasNoScreen(_ flow: Flow) -> Bool {
    !flow.nodes.contains { !$0.isOff && document.catalog[$0.type]?.isScreen == true }
  }
}

/// It works, but there is nothing to see.
private struct NoScreen: View {
  let document: FlowDocument

  var body: some View {
    VStack(spacing: 12) {
      Text("This flow has no picture").font(.system(size: 15, weight: .semibold))
      if document.screenNode == nil {
        Text("Show draws the boxes and names on the video.")
          .font(.system(size: 13)).foregroundStyle(Look.ink2)
        Button("Add Show", systemImage: "plus") { document.addShow() }
          .buttonStyle(SmallButtonStyle())
      }
    }
  }
}

/// Before the first start: what will happen, or what is missing.
private struct PreviewStart: View {
  let document: FlowDocument

  var body: some View {
    VStack(spacing: 16) {
      if document.flow.nodes.isEmpty {
        title("Nothing to run yet", "Put a few nodes together in Build first.")
        Button("Go to Build") { document.isPreview = false }.buttonStyle(MainButtonStyle())
      } else if document.isWrong {
        title("Almost ready", "This has to be fixed before the flow can run.")
        ProblemList(document: document).board()
      } else {
        title(
          "Press Run to see your flow work",
          "It runs until you stop it. You can change settings on the way.")
        VStack(alignment: .leading, spacing: 9) {
          if document.screenNode == nil {
            HStack(spacing: 10) {
              Label("Show is missing, so there is no picture", systemImage: "display")
              Button("Add Show") { document.addShow() }.buttonStyle(SmallButtonStyle())
            }
          }
          ForEach(document.outputNodes) { node in
            Label(promise(node), systemImage: NodeLook.of(document.catalog[node.type]).symbol)
          }
        }
        .font(.system(size: 13))
        .foregroundStyle(Look.ink2)
      }
    }
    .padding(24)
  }

  private func title(_ text: String, _ more: String) -> some View {
    VStack(spacing: 4) {
      Text(text).font(.system(size: 20, weight: .semibold))
      Text(more).font(.system(size: 13)).foregroundStyle(Look.ink2)
    }
    .multilineTextAlignment(.center)
  }

  /// "Save: plates.csv in Movies"
  private func promise(_ node: Node) -> String {
    let type = document.catalog[node.type]
    let title = type?.title ?? node.type
    for setting in type?.settings ?? [] where setting.editor == "save" {
      if let path = setting.value(in: node).stringValue, !path.isEmpty {
        let file = FilePaths.full(path, in: document.folder)
        return
          "\(title) writes to \(file.lastPathComponent) in \(file.deletingLastPathComponent().lastPathComponent)"
      }
    }
    return "\(title): \(type?.summary(of: node) ?? "")"
  }
}
