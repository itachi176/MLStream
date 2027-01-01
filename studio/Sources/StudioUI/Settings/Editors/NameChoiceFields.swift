import FlowEngine
import FlowModel
import SwiftUI

/// The name of a value, or one of the words that the setting knows.
struct ValueNameField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let now = setting.value(in: node).stringValue ?? ""
    let report = document.report.nodes[node.id]
    let values = report?.values ?? []
    let option = setting.options.first { $0.value == now }
    ChoiceButton(
      title: option?.label ?? now,
      isWrong: report != nil && option == nil && !values.contains { $0.covers(now) },
      groups: [setting.optionGroup]
        + ValueChoices.groups(values, things: [], document: document),
      chosen: [now]
    ) { document.set(setting, of: node.id, to: .string($0)) }
  }
}

/// A Detect before this node.
struct NodeField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let now = setting.value(in: node).stringValue ?? ""
    let report = document.report.nodes[node.id]
    let nodes = report?.things ?? []
    let option = setting.options.first { $0.value == now }
    ChoiceButton(
      title: option?.label ?? ValueChoices.title(of: now, in: document),
      isWrong: report != nil && option == nil && !nodes.contains { $0.from == now },
      groups: [
        setting.optionGroup,
        ChoiceGroup(title: "Before this node", choices: nodes.map { Choice($0.from, say($0)) }),
      ],
      chosen: [now], takesAnything: false
    ) { document.set(setting, of: node.id, to: .string($0)) }
  }

  /// "Detect: car, truck"
  private func say(_ things: NodeReport.Things) -> String {
    let title = ValueChoices.title(of: things.from, in: document)
    guard let names = things.names, !names.isEmpty, names.count < 5 else { return title }
    return "\(title): \(names.joined(separator: ", "))"
  }
}

extension Setting {
  /// What it may be besides names.
  var optionGroup: ChoiceGroup {
    ChoiceGroup(title: "", choices: options.filter(\.isReady).map { Choice($0.value, $0.label) })
  }
}
