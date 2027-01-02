import FlowEngine
import FlowModel
import SwiftUI

/// A sample flow: which nodes it has, and what it is for. A video can be
/// dropped on it.
struct ExampleCard: View {
  let workspace: Workspace
  let example: Example
  @State private var isTarget = false

  var body: some View {
    Button {
      workspace.start(example)
    } label: {
      VStack(alignment: .leading, spacing: 12) {
        NodeRow(looks: looks)
        VStack(alignment: .leading, spacing: 3) {
          Text(example.title).font(.system(size: 14, weight: .semibold))
          Text(example.say)
            .font(.system(size: 12))
            .foregroundStyle(Look.ink2)
            .lineLimit(2, reservesSpace: true)
        }
        .multilineTextAlignment(.leading)
      }
    }
    .buttonStyle(StartCardStyle(isMarked: isTarget))
    .dropDestination(for: URL.self) { urls, _ in
      let videos = urls.filter(\.isVideo)
      if !videos.isEmpty { workspace.start(example, with: videos) }
      return !videos.isEmpty
    } isTargeted: {
      isTarget = $0
    }
    .accessibilityLabel("Example: \(example.title). \(example.say)")
    .accessibilityIdentifier("example.\(example.id)")
  }

  private var looks: [NodeLook] {
    example.flow.inOrder.compactMap { example.flow[$0] }
      .map { NodeLook.of(workspace.catalog[$0.type]) }
  }
}

/// The nodes as small tiles on one wire.
private struct NodeRow: View {
  let looks: [NodeLook]
  private static let most = 7

  var body: some View {
    HStack(spacing: 0) {
      let shown = looks.prefix(looks.count > Self.most ? Self.most - 1 : Self.most)
      ForEach(Array(shown.enumerated()), id: \.offset) { i, look in
        if i > 0 { Rectangle().fill(Look.wire).frame(width: 5, height: 1.5) }
        NodeTile(look: look, size: 22)
      }
      if looks.count > shown.count {
        Text("+\(looks.count - shown.count)")
          .font(.system(size: 11, weight: .medium))
          .foregroundStyle(Look.ink2)
          .padding(.leading, 6)
      }
    }
    .accessibilityHidden(true)
  }
}
