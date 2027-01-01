import FlowEngine
import FlowModel
import SwiftUI

/// The values that the code of a Python node makes.
struct OutputsField: View {
  private static let types = [Choice("number", "a number"), Choice("text", "a text")]
  private static let owners = [Choice("row", "of each thing"), Choice("image", "of the image")]

  let document: FlowDocument
  let node: Node
  let setting: Setting
  let outputs: [JSONObject]

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array(outputs.enumerated()), id: \.offset) { i, output in
        HStack(spacing: 6) {
          TextField("name", text: text(i, "name", standard: ""))
            .textFieldStyle(.roundedBorder)
            .frame(minWidth: 70, maxWidth: 150)
          PickField(name: "Type", choices: Self.types, selection: text(i, "type", standard: ""))
          PickField(name: "Of", choices: Self.owners, selection: text(i, "of", standard: "row"))
          Spacer(minLength: 0)
          IconButton("Remove", symbol: "xmark") {
            var new = outputs
            new.remove(at: i)
            set(new)
          }
        }
        .padding(6)
        .background(Look.ground, in: .rect(cornerRadius: 8))
      }
      Button("Add a value", systemImage: "plus") {
        set(outputs + [JSONObject([("name", .string(freeName)), ("type", "number")])])
      }
      .buttonStyle(AddButtonStyle())
    }
  }

  private var freeName: String {
    let names = outputs.map { $0["name"]?.stringValue }
    return (1...).lazy.map { $0 == 1 ? "value" : "value\($0)" }.first { !names.contains($0) }!
  }

  private func text(_ i: Int, _ key: String, standard: String) -> Binding<String> {
    Binding(get: { outputs[i][key]?.stringValue ?? standard }) { text in
      var new = outputs
      new[i][key] = text == standard && key == "of" ? nil : .string(text)
      set(new, key: "\(i).\(key)")
    }
  }

  private func set(_ outputs: [JSONObject], key: String? = nil) {
    document.set(setting, of: node.id, to: .array(outputs.map(JSONValue.object)), part: key)
  }
}
