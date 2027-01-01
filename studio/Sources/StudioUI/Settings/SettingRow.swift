import FlowEngine
import FlowModel
import SwiftUI

struct SettingRow: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting
  let isWrong: Bool
  let isShown: Bool

  var body: some View {
    layout {
      Text(setting.label)
        .font(.system(size: 13))
        .foregroundStyle(Look.ink2)
        .frame(width: isTall ? nil : 190, alignment: .leading)
      field
        .frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityLabel(setting.label)
    }
    .padding(6)
    .background(isShown ? Look.soft : .clear, in: .rect(cornerRadius: 8))
    .overlay {
      if isWrong { RoundedRectangle(cornerRadius: 8).strokeBorder(Look.red.opacity(0.6)) }
    }
    .padding(-6)
  }

  private var isTall: Bool { setting.editor == "code" || setting.editor == "files" }

  private var layout: AnyLayout {
    isTall
      ? AnyLayout(VStackLayout(alignment: .leading, spacing: 6))
      : AnyLayout(HStackLayout(alignment: .firstTextBaseline, spacing: 12))
  }

  @ViewBuilder private var field: some View {
    let value = setting.value(in: node)
    switch setting.kind {
    case .pick(let options):
      Picker(setting.label, selection: pick) {
        ForEach(options) { Text($0.label).tag($0.value).disabled(!$0.isReady) }
        if let now = value.stringValue, !options.contains(where: { $0.value == now }) {
          Text(now).tag(now)
        }
      }
      .labelsHidden()
      .fixedSize()
    case .number(let min, let max, _, let unit):
      NumberField(value: value.doubleValue, range: min...max, unit: unit) {
        set($0.map(JSONValue.number) ?? setting.standard)
      }
    case .on:
      Toggle(setting.label, isOn: Binding(get: { value.boolValue ?? false }) { set(.bool($0)) })
        .labelsHidden()
        .toggleStyle(.switch)
        .controlSize(.small)
    case .text, .json:
      switch setting.editor {
      case "files": FilesField(document: document, node: node, setting: setting)
      case "code": CodeField(text: value.stringValue ?? "") { set(.string($0)) }
      default: ValueField(setting: setting, value: value) { set($0) }
      }
    }
  }

  private var pick: Binding<String> {
    Binding(get: { setting.value(in: node).stringValue ?? "" }) { set(.string($0)) }
  }

  private func set(_ value: JSONValue) { document.set(setting, of: node.id, to: value) }
}
