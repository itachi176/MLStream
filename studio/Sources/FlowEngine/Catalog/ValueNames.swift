import FlowModel

/// Nodes know the values of others by their names: when a Line gets another
/// name, the nodes behind it must follow.
extension Flow {
  /// The nodes behind `id` that use one of its values, as far as nobody else
  /// makes it, too.
  public func users(of id: String, catalog: Catalog, report: FlowReport) -> [String] {
    let values = report.nodes[id]?.gives ?? []
    return nodes.filter { node in
      guard node.id != id, leads(from: id, to: node.id) else { return false }
      let others = (report.nodes[node.id]?.values ?? []).filter { $0.from != id }
      let own = values.filter { value in !others.contains { $0.name == value.name } }
      return Self.names(in: node, catalog).contains { name in own.contains { $0.covers(name) } }
    }.map(\.id)
  }

  /// `old` and `new`: what the node made before and makes now, in order.
  public mutating func rename(
    _ old: [NodeReport.Value], to new: [NodeReport.Value], in ids: [String], catalog: Catalog
  ) {
    let change = { (name: String) -> String in
      guard let i = old.firstIndex(where: { $0.covers(name) }), new.indices.contains(i)
      else { return name }
      return new[i].name + name.dropFirst(old[i].name.count)
    }
    for id in ids {
      guard let node = self[id], let type = catalog[node.type] else { continue }
      for setting in type.settings {
        guard let now = node.settings[setting.key] ?? setting.given else { continue }
        switch setting.editor {
        case "value":
          if let name = now.stringValue, change(name) != name {
            set(setting.key, of: id, to: .string(change(name)))
          }
        case "rules":
          guard var rules = now.rules else { continue }
          for i in rules.indices { rules[i].name = change(rules[i].name) }
          if JSONValue(rules) != now { set(setting.key, of: id, to: JSONValue(rules)) }
        default: break
        }
      }
    }
  }

  private static func names(in node: Node, _ catalog: Catalog) -> [String] {
    (catalog[node.type]?.settings ?? []).flatMap { setting -> [String] in
      let value = setting.value(in: node)
      return switch setting.editor {
      case "value": [value.stringValue ?? ""]
      case "rules": value.rules?.map(\.name) ?? []
      default: []
      }
    }
  }
}

extension Setting {
  /// A default that can be the name of a value.
  fileprivate var given: JSONValue? { editor == "value" ? standard : nil }
}
