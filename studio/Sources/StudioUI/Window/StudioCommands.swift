import FlowModel
import SwiftUI

/// The menu bar.
public struct StudioCommands: Commands {
  let workspace: Workspace?

  public init(workspace: Workspace?) { self.workspace = workspace }

  public var body: some Commands {
    CommandGroup(replacing: .newItem) {
      Button("New Flow") { workspace?.new() }.keyboardShortcut("n")
      Button("Open…") { FilePanels.chooseFlows().forEach { workspace?.open($0) } }
        .keyboardShortcut("o")
      Button("Close Flow") { if let document { workspace?.close(document) } }
        .keyboardShortcut("w")
        .disabled(document == nil)
    }
    CommandGroup(replacing: .saveItem) {
      Button("Save") {
        if let document { workspace?.save(document, place: WorkspaceAlerts.place) }
      }
      .keyboardShortcut("s")
      .disabled(document == nil)
      Button("Save As…") {
        if let document, let url = WorkspaceAlerts.place(document) {
          workspace?.save(document, as: url)
        }
      }
      .keyboardShortcut("s", modifiers: [.command, .shift])
      .disabled(document == nil)
    }
    CommandGroup(replacing: .undoRedo) {
      Button("Undo \(document?.history.undoName ?? "")") { document?.undo() }
        .keyboardShortcut("z")
        .disabled(document?.history.undoName == nil)
      Button("Redo \(document?.history.redoName ?? "")") { document?.redo() }
        .keyboardShortcut("z", modifiers: [.command, .shift])
        .disabled(document?.history.redoName == nil)
    }
    CommandMenu("Node") {
      if let document, !document.selection.isEmpty {
        NodeMenu(document: document, ids: document.selection, hasKeys: true)
      } else {
        Text("Choose a node first")
      }
    }
    CommandMenu("Test") {
      Button("Test") { document?.startTest() }
        .keyboardShortcut("r")
        .disabled(document?.canTest != true)
      Button("Stop") { document?.stopTest() }
        .keyboardShortcut(".")
        .disabled(document?.test.isRunning != true)
      Divider()
      Button("Next Image") { document?.test.step(1) }
        .keyboardShortcut(.rightArrow, modifiers: .command)
        .disabled(document?.test.images.isEmpty != false)
      Button("Previous Image") { document?.test.step(-1) }
        .keyboardShortcut(.leftArrow, modifiers: .command)
        .disabled(document?.test.images.isEmpty != false)
      Divider()
      Button("Close Results") { document?.closeTest() }
        .disabled(document?.test.isShown != true)
    }
    CommandMenu("Preview") {
      Button("Run") { document?.startPlay() }
        .keyboardShortcut("r", modifiers: [.command, .shift])
        .disabled(document?.canPlay != true || document?.isWrong == true)
      Button("Stop") { document?.stopPlay() }
        .keyboardShortcut(".", modifiers: [.command, .shift])
        .disabled(document?.play.isRunning != true)
      Button("Restart") { document?.restartPlay() }
        .disabled(document?.play.state != .running)
    }
    CommandGroup(before: .toolbar) {
      Button("Home") { workspace?.goHome() }.keyboardShortcut("h", modifiers: [.command, .shift])
      Button("Build") { document?.isPreview = false }.keyboardShortcut("1")
        .disabled(document == nil)
      Button("Preview") { document?.isPreview = true }.keyboardShortcut("2")
        .disabled(document == nil)
      Divider()
      Button("Show All") {
        if let document { document.canvas.showAll(document.flow, panelIsOpen: document.isPanelOpen) }
      }
      .keyboardShortcut("0")
      Button("Zoom In") { zoom(1.25) }.keyboardShortcut("+")
      Button("Zoom Out") { zoom(0.8) }.keyboardShortcut("-")
      Button("Tidy Up") { document?.arrange() }.keyboardShortcut("t", modifiers: [.command, .shift])
      Divider()
      Button("Next Flow") { workspace?.step(1) }.keyboardShortcut(.tab, modifiers: .control)
      Button("Previous Flow") { workspace?.step(-1) }
        .keyboardShortcut(.tab, modifiers: [.control, .shift])
      Divider()
    }
  }

  private var document: FlowDocument? { workspace?.current }

  private func zoom(_ factor: CGFloat) {
    if let canvas = document?.canvas { canvas.zoom(by: factor, at: canvas.middle) }
  }
}
