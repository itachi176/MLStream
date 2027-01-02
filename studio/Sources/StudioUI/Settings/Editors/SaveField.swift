import FlowEngine
import FlowModel
import SwiftUI

/// A file to write. Its ending says how.
struct SaveField: View {
  private static let kinds = [
    Choice("csv", "Table (.csv)"), Choice("jsonl", "JSON lines (.jsonl)"),
  ]

  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let path = path
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 6) {
        TextField("", text: Binding(get: { path }, set: { set($0) }))
          .textFieldStyle(.roundedBorder)
        Button("Choose…") {
          if let url = FilePanels.placeForResults(
            (path as NSString).lastPathComponent, in: document.folder)
          {
            document.endTyping()
            set(FilePaths.short(url, from: document.folder))
          }
        }
        .buttonStyle(SmallButtonStyle())
      }
      PickField(name: "Kind of file", choices: Self.kinds, selection: kind)
    }
  }

  private var path: String { setting.value(in: node).stringValue ?? "" }

  private var kind: Binding<String> {
    Binding(get: { (path as NSString).pathExtension.lowercased() }) { new in
      let name = (path as NSString).deletingPathExtension
      document.endTyping()
      set("\(name.isEmpty ? "results" : name).\(new)")
    }
  }

  private func set(_ path: String) { document.set(setting, of: node.id, to: .string(path)) }
}
