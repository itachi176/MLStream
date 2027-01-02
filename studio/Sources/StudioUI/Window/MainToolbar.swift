import SwiftUI

/// Tabs, Build or Preview, and Test.
struct MainToolbar: ToolbarContent {
  @Bindable var workspace: Workspace

  var body: some ToolbarContent {
    ToolbarItem(placement: .navigation) { TabsBar(workspace: workspace) }
      .sharedBackgroundVisibility(.hidden)
    ToolbarSpacer(.flexible)
    ToolbarItem(placement: .primaryAction) {
      HStack(spacing: 12) {
        if let document = workspace.current {
          Picker("View", selection: Bindable(document).isPreview) {
            Text("Build").tag(false)
            Text("Preview").tag(true)
          }
          .pickerStyle(.segmented)
          .labelsHidden()
          if document.isPreview {
            RunButton(document: document)
          } else {
            TestButton(document: document).id(document.id)
          }
        }
      }
      .padding(.trailing, 4)
    }
    .sharedBackgroundVisibility(.hidden)
  }
}

struct TabsBar: View {
  let workspace: Workspace

  var body: some View {
    HStack(spacing: 2) {
      HomeTab(workspace: workspace)
      ForEach(workspace.documents) { document in
        FlowTab(workspace: workspace, document: document)
      }
      IconButton("New flow", symbol: "plus") { workspace.new() }
    }
  }
}

/// Always there, and cannot be closed.
private struct HomeTab: View {
  let workspace: Workspace

  var body: some View {
    let isCurrent = workspace.current == nil
    Button {
      workspace.goHome()
    } label: {
      Label("Home", systemImage: "house")
        .labelStyle(.titleAndIcon)
        .font(.system(size: 13, weight: isCurrent ? .semibold : .regular))
        .foregroundStyle(isCurrent ? Look.ink : Look.ink2)
        .fixedSize()
        .padding(.horizontal, 12)
        .frame(height: 30)
        .modifier(TabShape(isCurrent: isCurrent))
    }
    .buttonStyle(.plain)
    .help("Your flows and samples")
    .accessibilityAddTraits(isCurrent ? .isSelected : [])
    .accessibilityIdentifier("tab.home")
  }
}

private struct TabShape: ViewModifier {
  let isCurrent: Bool

  func body(content: Content) -> some View {
    content
      .background(isCurrent ? Look.panel : .clear, in: .rect(cornerRadius: 9))
      .overlay { if isCurrent { RoundedRectangle(cornerRadius: 9).strokeBorder(Look.hair) } }
      .contentShape(.rect)
  }
}

private struct FlowTab: View {
  let workspace: Workspace
  let document: FlowDocument
  @State private var isHovered = false

  var body: some View {
    let isCurrent = workspace.current === document
    HStack(spacing: 4) {
      if document.play.isRunning {
        Image(systemName: "play.fill")
          .font(.system(size: 8))
          .foregroundStyle(Look.green)
          .accessibilityLabel("Running")
      }
      Button(document.title) { workspace.current = document }
        .buttonStyle(.plain)
        .font(.system(size: 13, weight: isCurrent ? .semibold : .regular))
        .foregroundStyle(isCurrent ? Look.ink : Look.ink2)
        .lineLimit(1)
        .frame(maxWidth: 160)
        .fixedSize()
        .accessibilityAddTraits(isCurrent ? .isSelected : [])
      Button("Close", systemImage: "xmark") { workspace.close(document) }
        .labelStyle(.iconOnly)
        .buttonStyle(.plain)
        .font(.system(size: 9, weight: .bold))
        .foregroundStyle(Look.ink2)
        .frame(width: 16, height: 16)
        .opacity(isHovered ? 1 : 0)
        .overlay {
          // not saved yet
          if !isHovered && !document.isSaved {
            Circle().fill(Look.ink2).frame(width: 6, height: 6)
              .accessibilityLabel("Not saved")
          }
        }
    }
    .padding(.leading, 12)
    .padding(.trailing, 6)
    .frame(height: 30)
    .modifier(TabShape(isCurrent: isCurrent))
    .onTapGesture { workspace.current = document }
    .onHover { isHovered = $0 }
    .help(document.file?.url.path(percentEncoded: false) ?? "Not saved yet")
  }
}
