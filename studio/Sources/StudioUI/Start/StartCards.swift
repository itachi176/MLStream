import SwiftUI

/// Straight to the canvas, with a Source on it.
struct BlankCard: View {
  let workspace: Workspace

  var body: some View {
    Button {
      workspace.new()
    } label: {
      StartLabel(symbol: "plus", title: "Blank flow", say: "Choose each node yourself")
    }
    .buttonStyle(StartCardStyle())
    .accessibilityIdentifier("start.blank")
  }
}

/// Dashed: something can be dropped here.
struct VideoCard: View {
  let workspace: Workspace
  @State private var isTarget = false

  var body: some View {
    Button {
      workspace.take(FilePanels.chooseFiles(kind: .video, in: .moviesDirectory))
    } label: {
      StartLabel(symbol: "film", title: "Drop a video here", say: "Or click to choose one")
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

struct CameraCard: View {
  let workspace: Workspace

  var body: some View {
    Button {
      workspace.startCamera()
    } label: {
      StartLabel(symbol: "video", title: "Connect a camera", say: "You need its RTSP address")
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
    HStack(spacing: 14) {
      Image(systemName: symbol)
        .font(.system(size: 19, weight: .medium))
        .frame(width: 44, height: 44)
        .background(Look.soft, in: .rect(cornerRadius: 11))
        .accessibilityHidden(true)
      VStack(alignment: .leading, spacing: 3) {
        Text(title).font(.system(size: 15, weight: .semibold))
        Text(say).font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
      .multilineTextAlignment(.leading)
      Spacer(minLength: 0)
    }
    .frame(minHeight: 52)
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
