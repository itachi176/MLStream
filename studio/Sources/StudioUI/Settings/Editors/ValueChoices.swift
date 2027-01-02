import FlowEngine

/// Values in groups: what every thing has, then what each node makes.
@MainActor
enum ValueChoices {
  /// More names than this: only "count …", the rest can be typed.
  private static let mostNames = 12

  static func groups(
    _ values: [NodeReport.Value], things: [NodeReport.Things], document: FlowDocument,
    id: (String) -> String = { $0 }
  ) -> [ChoiceGroup] {
    var order: [String] = []
    var found: [String: [Choice]] = [:]
    let names = things.flatMap { $0.names ?? [] }
    for value in values {
      let title = value.from.map { Self.title(of: $0, in: document) } ?? "Always there"
      if found[title] == nil { order.append(title) }
      var new = [value.name]
      if value.hasGroups && names.count <= mostNames { new += names.map { "\(value.name) \($0)" } }
      for name in new where !(found[title] ?? []).contains(where: { $0.id == id(name) }) {
        found[title, default: []].append(Choice(id(name), name))
      }
    }
    return order.map { ChoiceGroup(title: $0, choices: found[$0] ?? []) }
  }

  /// "Count", or "Count (count2)" when there are two.
  static func title(of node: String, in document: FlowDocument) -> String {
    let title = document.title(of: node)
    let isOnly = document.flow.nodes.filter { document.title(of: $0.id) == title }.count < 2
    return isOnly ? title : "\(title) (\(node))"
  }
}
