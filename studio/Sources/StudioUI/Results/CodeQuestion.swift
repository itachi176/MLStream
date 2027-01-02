import FlowModel
import SwiftUI

/// Before code runs that was not written here.
struct CodeQuestion: ViewModifier {
  struct Ask {
    let node: Node
    let run: @MainActor () -> Void
  }

  let document: FlowDocument

  func body(content: Content) -> some View {
    content.alert(
      "Run the code in this flow?",
      isPresented: Binding(get: { document.codeQuestion != nil }) {
        if !$0 { document.codeQuestion = nil }
      }, presenting: document.codeQuestion
    ) { ask in
      Button("Run It") { Task { ask.run() } }
      Button("Show the Code") { document.choose(ask.node.id) }
      Button("Cancel", role: .cancel) {}
    } message: { ask in
      Text(
        "\(document.title(of: ask.node.id)) has code that was not written in this app. Code can read and change all your files. Run it only if you trust who made it."
      )
    }
  }
}
