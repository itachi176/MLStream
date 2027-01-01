import FlowModel
import SwiftUI

/// Before code runs that was not written here.
struct CodeQuestion: ViewModifier {
  let document: FlowDocument

  func body(content: Content) -> some View {
    content.alert(
      "Run the code in this flow?",
      isPresented: Binding(get: { !document.test.asks.isEmpty }) {
        if !$0 { document.test.asks = [] }
      }, presenting: document.test.asks.first
    ) { node in
      Button("Run It") { Task { document.startTest(trusting: true) } }
      Button("Show the Code") { document.choose(node.id) }
      Button("Cancel", role: .cancel) {}
    } message: { node in
      Text(
        "\(document.title(of: node.id)) has code that was not written in this app. Code can read and change all your files. Run it only if you trust who made it."
      )
    }
  }
}
