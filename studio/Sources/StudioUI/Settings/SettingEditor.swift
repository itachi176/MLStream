import FlowEngine
import FlowModel
import SwiftUI

/// What the catalog asks for. An editor that we do not know, or a value that
/// ours cannot show, is a line of text: nothing is out of reach.
struct SettingEditor: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting
  /// There is a window of its own for it.
  var isLarge = false

  var body: some View {
    let value = setting.value(in: node)
    switch setting.kind {
    case .pick(let options):
      PickField(
        name: setting.label, choices: options.map { Choice($0.value, $0.label) },
        later: Set(options.filter { !$0.isReady }.map(\.value)), selection: pick)
    case .number(let min, let max, _, let unit):
      NumberField(value: value.doubleValue, range: min...max, unit: unit) {
        set($0.map(JSONValue.number) ?? setting.standard)
      }
    case .on:
      Toggle(setting.label, isOn: Binding(get: { value.boolValue ?? false }) { set(.bool($0)) })
        .labelsHidden()
        .toggleStyle(.switch)
        .controlSize(.small)
    case .text, .json: special(value)
    }
  }

  @ViewBuilder private func special(_ value: JSONValue) -> some View {
    switch setting.editor {
    case "files": FilesField(document: document, node: node, setting: setting)
    case "cameras": CamerasField(document: document, node: node, setting: setting)
    case "model": ModelField(document: document, node: node, setting: setting)
    case "labels": LabelsField(document: document, node: node, setting: setting)
    case "value": ValueNameField(document: document, node: node, setting: setting)
    case "node": NodeField(document: document, node: node, setting: setting)
    case "name": NameField(document: document, node: node, setting: setting)
    case "save": SaveField(document: document, node: node, setting: setting)
    case "code":
      CodeField(text: value.stringValue ?? "", wrongLine: wrongLine) { set(.string($0)) }
        .clipShape(.rect(cornerRadius: 8))
    case "line", "area", "box":
      if let places = Places(value) {
        PlaceField(
          document: document, node: node, setting: setting,
          kind: setting.editor == "line" ? .line : setting.editor == "area" ? .area : .box,
          places: places, isLarge: isLarge)
      } else {
        line(value)
      }
    case "rules":
      if let rules = value.rules {
        RulesField(document: document, node: node, setting: setting, rules: rules)
      } else {
        line(value)
      }
    case "outputs":
      if let outputs = value.arrayValue, outputs.allSatisfy({ $0.objectValue != nil }) {
        OutputsField(
          document: document, node: node, setting: setting,
          outputs: outputs.compactMap(\.objectValue))
      } else {
        line(value)
      }
    default: line(value)
    }
  }

  private func line(_ value: JSONValue) -> some View {
    ValueField(setting: setting, value: value) { set($0) }
  }

  private var wrongLine: Int? {
    document.issues(of: node.id).filter { $0.setting == setting.key }
      .compactMap { CodeField.line(in: $0.text) }.first
  }

  private var pick: Binding<String> {
    Binding(get: { setting.value(in: node).stringValue ?? "" }) { set(.string($0)) }
  }

  private func set(_ value: JSONValue) { document.set(setting, of: node.id, to: value) }
}
