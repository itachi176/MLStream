import FlowModel
import SwiftUI

/// For one node or all chosen ones: on the canvas with the right button, and
/// in the menu bar.
public struct NodeMenu: View {
  let document: FlowDocument
  let ids: Set<String>
  /// Shortcuts belong to the menu bar only.
  let hasKeys: Bool

  public init(document: FlowDocument, ids: Set<String>, hasKeys: Bool = false) {
    self.document = document
    self.ids = ids
    self.hasKeys = hasKeys
  }

  public var body: some View {
    if ids.count == 1, let id = ids.first {
      Button("Add a Node After") { document.openPicker(after: id) }
        .disabled(document.flow[id].flatMap { document.catalog[$0.type]?.isOutput } == true)
      Menu("Connect To") {
        ForEach(document.targets(from: id)) { node in
          Button("\(document.title(of: node.id)) (\(node.id))") {
            document.connect(Wire(from: WireEnd(id, port: document.firstPort(of: id)), to: node.id))
          }
        }
      }
      .disabled(document.targets(from: id).isEmpty)
      Divider()
    }
    let isOff = ids.allSatisfy { document.flow[$0]?.isOff == true }
    Button(isOff ? "Turn On" : "Turn Off") { document.setOn(isOff, ids) }
    Button("Duplicate") {
      document.selection = ids
      document.duplicate()
    }
    .keyboardShortcut(hasKeys ? KeyboardShortcut("d") : nil)
    Button("Delete") {
      document.selection = ids
      document.deleteSelection()
    }
  }
}

extension FlowDocument {
  /// Nodes that a new wire from this one may go to.
  func targets(from id: String) -> [Node] {
    guard let node = flow[id], catalog[node.type]?.isOutput != true else { return [] }
    let end = WireEnd(id, port: firstPort(of: id))
    return flow.nodes.filter {
      let wire = Wire(from: end, to: $0.id)
      return catalog[$0.type]?.group != "Source" && !flow.wires.contains(wire)
        && !flow.makesCircle(wire)
    }
  }
}
