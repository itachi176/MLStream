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
        NothingYet(name: "Input", detail: from)
        Divider()
        SettingsForm(document: document, node: node, type: type)
          .frame(minWidth: 420, maxWidth: .infinity)
        Divider()
        NothingYet(name: "Output", detail: "")
      }
    }
    .foregroundStyle(Look.ink)
    .frame(height: CanvasState.panelHeight)
    .floating(corner: 16)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Settings of \(type?.title ?? node.type)")
  }

  private var from: String {
    let names = document.flow.wires(into: node.id).map { document.title(of: $0.from.node) }
    return names.isEmpty ? "" : "from " + names.joined(separator: ", ")
  }
}

/// Input and Output are filled by Test.
private struct NothingYet: View {
  let name: String
  let detail: String

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack(spacing: 8) {
        Text(name).font(.system(size: 13, weight: .semibold))
        Text(detail).font(.system(size: 13)).foregroundStyle(Look.ink2).lineLimit(1)
      }
      Text("Test will show images and results here.")
        .font(.system(size: 12))
        .foregroundStyle(Look.ink2)
        .multilineTextAlignment(.center)
        .padding(12)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Look.ground, in: .rect(cornerRadius: 10))
    }
    .padding(16)
    .frame(minWidth: 180, maxWidth: .infinity)
  }
}
