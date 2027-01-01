import FlowModel
import SwiftUI

/// Name of the flow, is it ready, and what is done to all of it.
struct FlowHeader: View {
  let document: FlowDocument
  @FocusState private var isNaming: Bool

  var body: some View {
    HStack(alignment: .top, spacing: 4) {
      VStack(alignment: .leading, spacing: 2) {
        TextField("Name of the flow", text: name)
          .textFieldStyle(.plain)
          .font(.system(size: 20, weight: .semibold))
          .focused($isNaming)
          .onSubmit { isNaming = false }
          .frame(maxWidth: 360)
          .fixedSize()
        Text("^[\(document.flow.nodes.count) node](inflect: true)")
          .font(.system(size: 13))
          .foregroundStyle(Look.ink2)
      }
      Spacer()
      StatusPill(document: document)
      IconButton("Undo", symbol: "arrow.uturn.backward") { document.undo() }
        .disabled(document.history.undoName == nil)
      IconButton("Tidy up", symbol: "square.grid.2x2") {
        document.arrange()
        showAll()
      }
      .disabled(document.flow.nodes.isEmpty)
      IconButton("Show all", symbol: "arrow.up.left.and.arrow.down.right") { showAll() }
        .disabled(document.flow.nodes.isEmpty)
    }
    .foregroundStyle(Look.ink)
    .padding(.leading, 24)
    .padding(.trailing, 16)
    .padding(.top, 8)
  }

  private func showAll() {
    document.canvas.showAll(document.flow, panelIsOpen: document.isPanelOpen)
  }

  private var name: Binding<String> {
    Binding(get: { document.title }) { new in
      if new != document.title { document.edit("Rename", key: "name") { $0.name = new } }
    }
  }
}
