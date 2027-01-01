import SwiftUI
import UniformTypeIdentifiers

/// All that the pointer can do, with keys.
struct CanvasKeys: ViewModifier {
  let document: FlowDocument

  func body(content: Content) -> some View {
    content
      .onKeyPress(keys: [.tab]) { press in
        document.selectNext(press.modifiers.contains(.shift) ? -1 : 1)
        return .handled
      }
      .onKeyPress(keys: [.leftArrow, .rightArrow, .upArrow, .downArrow]) { press in
        let direction: FlowDocument.Direction =
          switch press.key {
          case .leftArrow: .left
          case .rightArrow: .right
          case .upArrow: .up
          default: .down
          }
        if press.modifiers.contains(.option) {
          document.nudge(direction)
        } else {
          document.selectNeighbour(direction)
        }
        return .handled
      }
      .onKeyPress(.return) {
        guard let node = document.selected else { return .ignored }
        document.choose(node.id)
        return .handled
      }
      // the key sends 7F, `.delete` is 08
      .onKeyPress(keys: ["\u{7F}", .delete, .deleteForward]) { _ in
        document.deleteSelection()
        return .handled
      }
      .onKeyPress("+") {
        guard let node = document.selected else { return .ignored }
        document.openPicker(after: node.id)
        return .handled
      }
      .onKeyPress(.escape) {
        document.canvas.picker = nil
        document.isPanelOpen = false
        document.selection = []
        document.selectedWire = nil
        return .handled
      }
      .onCommand(#selector(NSResponder.selectAll(_:))) {
        document.selection = Set(document.flow.nodes.map(\.id))
      }
      .onDeleteCommand { document.deleteSelection() }
      .onCopyCommand { provider }
      .onCutCommand {
        defer { document.deleteSelection() }
        return provider
      }
      .onPasteCommand(of: [.utf8PlainText]) { providers in
        for provider in providers {
          _ = provider.loadObject(ofClass: String.self) { text, _ in
            guard let text else { return }
            Task { @MainActor in document.paste(text) }
          }
        }
      }
  }

  private var provider: [NSItemProvider] {
    document.copied.map { [NSItemProvider(object: $0 as NSString)] } ?? []
  }
}
