import FlowEngine
import FlowModel
import SwiftUI

/// A model that the engine knows, or a file of Core ML.
struct ModelField: View {
  /// No model has this name.
  private static let own = "\u{1F}file"

  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let value = setting.value(in: node)
    VStack(alignment: .leading, spacing: 6) {
      PickField(
        name: setting.label,
        choices: setting.options.filter(\.isReady).map { Choice($0.value, $0.label) }
          + [Choice(Self.own, "My own model")],
        selection: choice)
      if let model = value.objectValue {
        OwnModel(document: document, setting: setting, model: model, set: set)
      } else if let note = setting.options.first(where: { $0.value == value.stringValue })?.note {
        Text(note)
          .font(.system(size: 12))
          .foregroundStyle(Look.ink2)
          .fixedSize(horizontal: false, vertical: true)
      }
    }
  }

  private var choice: Binding<String> {
    Binding(get: { setting.value(in: node).stringValue ?? Self.own }) { new in
      if new != Self.own {
        set(.string(new))
      } else if let url = FilePanels.chooseFile(like: nil, kind: .model, in: document.folder) {
        document.useModel(url, setting, of: node.id)
      }
    }
  }

  private func set(_ value: JSONValue) {
    document.endTyping()
    document.set(setting, of: node.id, to: value)
  }
}

/// {"file": ..., "kind": ..., "labels": ...}
private struct OwnModel: View {
  let document: FlowDocument
  let setting: Setting
  let model: JSONObject
  let set: (JSONValue) -> Void

  var body: some View {
    FileRow(symbol: "cube", path: model["file"]?.stringValue ?? "", name: "Change") {
      if let url = FilePanels.chooseFile(like: nil, kind: .model, in: document.folder) {
        change("file", FilePaths.short(url, from: document.folder))
      }
    }
    if !setting.kinds.isEmpty {
      PickField(
        name: "Kind of model", choices: setting.kinds.map { Choice($0.value, $0.label) },
        selection: kind)
    }
    if let labels = model["labels"]?.stringValue {
      FileRow(symbol: "list.bullet", path: labels, name: "Remove") { change("labels", nil) }
    } else {
      Button("Add a list of names") {
        if let url = FilePanels.chooseFile(like: nil, kind: .names, in: document.folder) {
          change("labels", FilePaths.short(url, from: document.folder))
        }
      }
      .buttonStyle(SmallButtonStyle())
      .help("A text file with one name on each line, if the model does not have them")
    }
  }

  private var kind: Binding<String> {
    Binding(get: { model["kind"]?.stringValue ?? "" }) { change("kind", $0) }
  }

  private func change(_ key: String, _ text: String?) {
    var new = model
    new[key] = text.map(JSONValue.string)
    set(.object(new))
  }
}

/// A chosen file and one thing to do with it.
struct FileRow: View {
  let symbol: String
  let path: String
  let name: String
  let action: () -> Void

  var body: some View {
    HStack(spacing: 8) {
      Image(systemName: symbol).foregroundStyle(Look.ink2)
      Text((path as NSString).lastPathComponent).lineLimit(1).truncationMode(.middle).help(path)
      Spacer(minLength: 8)
      Button(name, action: action).buttonStyle(SmallButtonStyle())
    }
    .font(.system(size: 13))
    .padding(.leading, 10)
    .padding(.trailing, 4)
    .frame(height: 34)
    .background(Look.ground, in: .rect(cornerRadius: 8))
  }
}
