import FlowEngine
import SwiftUI

/// A flow of the user. What else can be done with it is under "...", and under
/// a click with the right button.
struct OwnFlowCard: View {
  let workspace: Workspace
  let own: OwnFlow
  @State private var isMissing = false

  var body: some View {
    Button {
      if isGone { isMissing = true } else { workspace.open(own) }
    } label: {
      FlowFace(looks: looks, title: own.title, tag: own.tag) { Text(own.say).lineLimit(1) }
    }
    .buttonStyle(StartCardStyle())
    .overlay(alignment: .topTrailing) {
      Menu("More", systemImage: "ellipsis") { actions }
        .menuStyle(.button)
        .menuIndicator(.hidden)
        .labelStyle(.iconOnly)
        .buttonStyle(QuietButtonStyle(width: 28))
        .fixedSize()
        .padding(.top, 12)
        .padding(.trailing, 10)
        .accessibilityLabel("More for \(own.title)")
    }
    .contextMenu { actions }
    .help(own.entry?.url.path(percentEncoded: false) ?? "Not saved yet")
    .confirmationDialog(
      "\(own.entry?.url.lastPathComponent ?? "") is not there any more", isPresented: $isMissing
    ) {
      Button("Find It…") { find() }
      Button("Remove from List") { remove() }
      Button("Cancel", role: .cancel) {}
    } message: {
      Text("It was moved, renamed or deleted.")
    }
    .accessibilityElement(children: .contain)
    .accessibilityIdentifier("own.\(own.title)")
  }

  private var isGone: Bool { own.document == nil && own.entry?.state == .missing }

  @ViewBuilder private var actions: some View {
    if isGone {
      Button("Find It…") { find() }
    } else {
      Button("Open") { workspace.open(own) }
    }
    if let url = own.entry?.url {
      if !isGone {
        Button("Duplicate") { workspace.duplicate(own) }
          .disabled(own.document == nil && own.entry?.state == .unreadable)
        Button("Show in Finder") { FilePanels.show(url) }
      }
      Divider()
      Button("Remove from List") { remove() }
    } else if let document = own.document {
      Button("Save As…") {
        if let url = WorkspaceAlerts.place(document) { workspace.save(document, as: url) }
      }
    }
    if let document = own.document {
      Button("Close") { workspace.close(document) }
    }
  }

  private func find() {
    guard let old = own.entry?.url, let new = FilePanels.findFlow(old) else { return }
    workspace.found(old, at: new)
  }

  private func remove() {
    if let url = own.entry?.url { workspace.shelf.remove(url) }
  }

  private var looks: [NodeLook] { own.types.map { NodeLook.of(workspace.catalog[$0]) } }
}
