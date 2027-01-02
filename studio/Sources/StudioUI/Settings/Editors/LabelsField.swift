import FlowEngine
import FlowModel
import SwiftUI

/// Everything that the model knows, or only some of it.
struct LabelsField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let report = document.report.nodes[node.id]
    let known = report?.labels
    let names = names
    let others = names.filter { known?.contains($0) != true }
    ChoiceButton(
      title: title,
      isWrong: known.map { known in names.contains { !known.contains($0) } } ?? false,
      groups: [
        setting.optionGroup,
        // first those that the model does not know: they can be taken away.
        // The others keep their places, or a click would hit the next one
        ChoiceGroup(
          title: known == nil ? "" : "Only",
          choices: others.map { Choice($0) } + (known ?? []).map { Choice($0) }),
      ],
      chosen: names.isEmpty ? Set(setting.options.prefix(1).map(\.value)) : Set(names),
      isMany: true, takesAnything: known == nil, pick: toggle
    )
  }

  private var names: [String] {
    setting.value(in: node).arrayValue?.compactMap(\.stringValue) ?? []
  }

  private var title: String {
    if names.isEmpty {
      let now = setting.value(in: node).stringValue
      return setting.options.first { $0.value == now }?.label ?? now ?? ""
    }
    return names.count > 4
      ? "\(names.prefix(3).joined(separator: ", ")) and \(names.count - 3) more"
      : names.joined(separator: ", ")
  }

  /// Without any it is everything again.
  private func toggle(_ name: String) {
    var new = names
    if setting.options.contains(where: { $0.value == name }) {
      new = []
    } else if let i = new.firstIndex(of: name) {
      new.remove(at: i)
    } else {
      new.append(name)
    }
    document.endTyping()
    document.set(
      setting, of: node.id, to: new.isEmpty ? setting.standard : .array(new.map(JSONValue.string)))
  }
}
