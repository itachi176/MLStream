import FlowEngine
import FlowModel
import SwiftUI

/// Instead of an empty canvas: a video, a camera, or a sample flow.
struct StartView: View {
  let workspace: Workspace

  var body: some View {
    ViewThatFits(in: .vertical) {
      content
      ScrollView { content }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .foregroundStyle(Look.ink)
    .background(Look.ground)
  }

  private var content: some View {
    VStack(alignment: .leading, spacing: 24) {
      VStack(alignment: .leading, spacing: 5) {
        Text("What should your flow look at?").font(.system(size: 26, weight: .semibold))
        Text("Begin with a video or a camera, then add what to do with it.")
          .font(.system(size: 14)).foregroundStyle(Look.ink2)
      }
      HStack(spacing: 14) {
        VideoCard(workspace: workspace)
        CameraCard(workspace: workspace)
      }
      if !workspace.examples.isEmpty {
        VStack(alignment: .leading, spacing: 12) {
          Text("Or start from an example").font(.system(size: 15, weight: .semibold))
          LazyVGrid(
            columns: [GridItem(.adaptive(minimum: 230), spacing: 14)], alignment: .leading,
            spacing: 14
          ) {
            ForEach(workspace.examples) { ExampleCard(workspace: workspace, example: $0) }
          }
        }
      }
      Button("Open a flow from a file") { FilePanels.chooseFlows().forEach(workspace.open) }
        .buttonStyle(QuietButtonStyle())
        .font(.system(size: 13, weight: .medium))
        .padding(.leading, -8)
    }
    .frame(maxWidth: 820)
    .padding(.leading, 104)
    .padding(.trailing, 32)
    .padding(.top, 84)
    .padding(.bottom, 24)
  }
}

/// Dashed: something can be dropped here.
private struct VideoCard: View {
  let workspace: Workspace
  @State private var isTarget = false

  var body: some View {
    Button {
      workspace.take(FilePanels.chooseFiles(kind: .video, in: .moviesDirectory))
    } label: {
      StartLabel(
        symbol: "film", title: "Drop a video here", say: "Or click to choose one")
    }
    .buttonStyle(StartCardStyle(isDashed: true, isMarked: isTarget))
    .dropDestination(for: URL.self) { urls, _ in
      workspace.take(urls)
    } isTargeted: {
      isTarget = $0
    }
    .accessibilityIdentifier("start.video")
  }
}

private struct CameraCard: View {
  let workspace: Workspace

  var body: some View {
    Button {
      workspace.current?.addCamera()
    } label: {
      StartLabel(
        symbol: "video", title: "Connect a camera",
        say: "You need its RTSP address")
    }
    .buttonStyle(StartCardStyle())
    .accessibilityIdentifier("start.camera")
  }
}

private struct StartLabel: View {
  let symbol: String
  let title: String
  let say: String

  var body: some View {
    HStack(spacing: 16) {
      Image(systemName: symbol)
        .font(.system(size: 22, weight: .medium))
        .frame(width: 52, height: 52)
        .background(Look.soft, in: .rect(cornerRadius: 13))
        .accessibilityHidden(true)
      VStack(alignment: .leading, spacing: 3) {
        Text(title).font(.system(size: 16, weight: .semibold))
        Text(say).font(.system(size: 13)).foregroundStyle(Look.ink2)
      }
      .multilineTextAlignment(.leading)
      Spacer(minLength: 0)
    }
    .frame(minHeight: 84)
  }
}

/// White, a little darker under the pointer.
struct StartCardStyle: ButtonStyle {
  var isDashed = false
  /// A file is held over it.
  var isMarked = false
  @State private var isHovered = false

  func makeBody(configuration: Configuration) -> some View {
    let shape = RoundedRectangle(cornerRadius: 14)
    configuration.label
      .padding(16)
      .frame(maxWidth: .infinity, alignment: .leading)
      .background(
        configuration.isPressed || isMarked ? Look.soft : isDashed ? .clear : Look.panel, in: shape
      )
      .overlay {
        shape.strokeBorder(
          isHovered || isMarked ? Look.ink2 : isDashed ? Look.wire : Look.hair,
          style: StrokeStyle(lineWidth: isMarked ? 2 : 1, dash: isDashed ? [5, 4] : []))
      }
      .contentShape(shape)
      .onHover { isHovered = $0 }
  }
}
