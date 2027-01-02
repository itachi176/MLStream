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
      FlowFace(looks: looks, title: example.title, tag: .sample) {
        Text(example.say).lineLimit(2, reservesSpace: true)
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
    .accessibilityLabel("Sample: \(example.title). \(example.say)")
    .accessibilityIdentifier("example.\(example.id)")
  }

  private var looks: [NodeLook] {
    example.flow.inOrder.compactMap { example.flow[$0] }
      .map { NodeLook.of(workspace.catalog[$0.type]) }
  }
}
