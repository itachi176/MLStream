import FlowEngine
import FlowModel
import SwiftUI

/// For all that has no editor of its own: words as they are, lists with
/// commas, the rest as JSON.
struct ValueField: View {
  let setting: Setting
  let value: JSONValue
  let change: (JSONValue) -> Void
  @State private var text = ""
  @FocusState private var isFocused: Bool

  var body: some View {
    TextField("", text: $text)
      .textFieldStyle(.roundedBorder)
      .font(.system(size: 13, design: isJSON ? .monospaced : .default))
      .foregroundStyle(parsed == nil ? Look.red : Look.ink)
      .focused($isFocused)
      .onChange(of: value, initial: true) { if parsed != value || !isFocused { text = said } }
      .onChange(of: text) { if let parsed, parsed != value { change(parsed) } }
      .onChange(of: isFocused) { if !isFocused { text = said } }
  }

  private var isJSON: Bool { said.hasPrefix("[") || said.hasPrefix("{") }

  private var said: String {
    if let word = value.stringValue { return word }
    if let list = value.arrayValue, !list.isEmpty {
      let words = list.compactMap(\.stringValue)
      if words.count == list.count, !words.contains(where: { $0.contains(",") }) {
        return words.joined(separator: ", ")
      }
    }
    return value == .null ? "" : value.text
  }

  private var parsed: JSONValue? {
    if setting.kind == .text { return .string(text) }
    let text = text.trimmingCharacters(in: .whitespaces)
    if text.isEmpty { return setting.standard }
    if text.hasPrefix("[") || text.hasPrefix("{") { return try? JSONValue(parsing: text) }
    if .string(text) == setting.standard || !isList { return .string(text) }
    return .array(
      text.split(separator: ",").map { .string($0.trimmingCharacters(in: .whitespaces)) })
  }

  private var isList: Bool { ["labels", "cameras"].contains(setting.editor) }
}
