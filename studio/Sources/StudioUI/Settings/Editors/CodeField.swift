import SwiftUI

struct CodeField: View {
  let text: String
  let change: (String) -> Void

  var body: some View {
    TextEditor(text: Binding(get: { text }, set: { change($0) }))
      .font(.system(size: 12, design: .monospaced))
      .autocorrectionDisabled()
      .scrollContentBackground(.hidden)
      .padding(8)
      .frame(minHeight: 120)
      .background(Look.ground, in: .rect(cornerRadius: 8))
  }
}
