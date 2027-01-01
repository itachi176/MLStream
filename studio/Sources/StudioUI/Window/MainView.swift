import FlowEngine
import SwiftUI

/// The window: one open flow.
public struct MainView: View {
  @Bindable var workspace: Workspace

  public init(workspace: Workspace) { self.workspace = workspace }

  public var body: some View {
    Group {
      if let document = workspace.current {
        Group {
          if document.isPreview {
            PreviewView(document: document)
          } else {
            DocumentView(document: document)
          }
        }
        .modifier(CodeQuestion(document: document))
        .id(document.id)
      }
    }
    .frame(minWidth: 900, minHeight: 600)
    .toolbar { MainToolbar(workspace: workspace) }
    .toolbar(removing: .title)
    .toolbarBackgroundVisibility(.hidden, for: .windowToolbar)
    .preferredColorScheme(.light)
    .dropDestination(for: URL.self) { urls, _ in
      let flows = urls.filter { $0.pathExtension == "json" }
      flows.forEach(workspace.open)
      return !flows.isEmpty
    }
    .modifier(WorkspaceAlerts(workspace: workspace))
  }
}

/// Canvas with its title, palette and the panel of the chosen node.
struct DocumentView: View {
  let document: FlowDocument

  var body: some View {
    FlowCanvas(document: document)
      .overlay(alignment: .top) { FlowHeader(document: document) }
      .overlay(alignment: .topLeading) {
        Palette(document: document).padding(.leading, 12).padding(.top, 92)
      }
      .overlay(alignment: .bottom) {
        VStack(spacing: 10) {
          if let note = document.note {
            Text(note)
              .font(.system(size: 13, weight: .medium))
              .foregroundStyle(.white)
              .padding(.horizontal, 14)
              .frame(height: 34)
              .background(Look.ink, in: .capsule)
              .task(id: note) {
                AccessibilityNotification.Announcement(note).post()
                try? await Task.sleep(for: .seconds(4))
                if !Task.isCancelled { document.note = nil }
              }
          }
          if document.test.isShown { TestBar(document: document) }
          if document.isPanelOpen, let node = document.selected {
            NodePanel(document: document, node: node)
          }
        }
        .padding(12)
      }
      .overlay(alignment: .topLeading) { PickerLayer(document: document) }
      .coordinateSpace(.named(FlowCanvas.space))
      .background(Look.ground)
  }
}
