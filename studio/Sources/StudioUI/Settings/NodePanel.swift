import FlowEngine
import FlowModel
import SwiftUI

/// The chosen node: Input, Settings, Output.
struct NodePanel: View {
  let document: FlowDocument
  let node: Node

  var body: some View {
    let type = document.catalog[node.type]
    VStack(spacing: 0) {
      HStack(spacing: 10) {
        NodeTile(look: NodeLook.of(type), size: 32)
        Text(type?.title ?? node.type).font(.system(size: 15, weight: .semibold))
        Text(type?.say ?? "").font(.system(size: 13)).foregroundStyle(Look.ink2)
        Spacer()
        ResultFormat(test: document.test)
        IconButton(node.isOff ? "Turn on" : "Turn off", symbol: "power") {
          document.setOn(node.isOff, [node.id])
        }
        IconButton("Delete", symbol: "trash") { document.deleteSelection() }
        IconButton("Close", symbol: "xmark") { document.isPanelOpen = false }
      }
      .padding(.leading, 16)
      .padding(.trailing, 10)
      .frame(height: 50)
      Divider()
      HStack(spacing: 0) {
        ResultPane(document: document, node: node, side: .input)
        Divider()
        SettingsForm(document: document, node: node, type: type)
          .frame(minWidth: 340, maxWidth: .infinity)
        Divider()
        ResultPane(document: document, node: node, side: .output)
      }
    }
    .foregroundStyle(Look.ink)
    .frame(height: CanvasState.panelHeight)
    .floating(corner: 16)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Settings of \(type?.title ?? node.type)")
  }
}
