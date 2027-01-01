import FlowModel
import SwiftUI

/// Questions and bad news. Each has a way on.
struct WorkspaceAlerts: ViewModifier {
  @Bindable var workspace: Workspace

  func body(content: Content) -> some View {
    content
      .alert(
        "Save \"\(workspace.closing?.title ?? "")\" before closing?",
        isPresented: isThere($workspace.closing), presenting: workspace.closing
      ) { document in
        Button("Save") {
          if workspace.save(document, place: Self.place) { workspace.remove(document) }
        }
        Button("Don't Save", role: .destructive) { workspace.remove(document) }
        Button("Cancel", role: .cancel) {}
      } message: { _ in
        Text("Your changes are lost if you don't save them.")
      }
      .alert(
        AppIssue(.flowChanged, "").title,
        isPresented: isThere($workspace.changed), presenting: workspace.changed
      ) { document in
        Button("Save Mine") { workspace.save(document, .always, place: Self.place) }
        Button("Open the One in the File") { workspace.takeFromFile(document) }
        Button("Cancel", role: .cancel) {}
      } message: { document in
        Text("\(document.file?.url.lastPathComponent ?? ""). \(AppIssue(.flowChanged, "").help)")
      }
      .modifier(IssueAlert(issue: $workspace.problem))
      .modifier(IssueAlert(issue: documentProblem))
  }

  static func place(_ document: FlowDocument) -> URL? {
    FilePanels.placeToSave(
      document.title, in: document.file?.url.deletingLastPathComponent())
  }

  private var documentProblem: Binding<AppIssue?> {
    Binding(get: { workspace.current?.problem }) { workspace.current?.problem = $0 }
  }
}

private struct IssueAlert: ViewModifier {
  @Binding var issue: AppIssue?

  func body(content: Content) -> some View {
    content.alert(issue?.title ?? "", isPresented: isThere($issue), presenting: issue) { issue in
      Button("OK") {}
      Button("Copy Details") {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString("[\(issue.code.rawValue)] \(issue.detail)", forType: .string)
      }
    } message: {
      Text("\($0.detail)\n\n\($0.help)")
    }
  }
}

@MainActor private func isThere<T: Sendable>(_ value: Binding<T?>) -> Binding<Bool> {
  Binding(get: { value.wrappedValue != nil }) { if !$0 { value.wrappedValue = nil } }
}
