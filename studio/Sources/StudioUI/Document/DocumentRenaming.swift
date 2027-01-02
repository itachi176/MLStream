import FlowEngine
import FlowModel

/// A value has a new name, but others still ask for the old one.
public struct Renaming: Sendable, Equatable {
  let node: String
  let setting: String
  /// What the node made under its old name.
  let old: [NodeReport.Value]
  public let users: [String]
}

extension FlowDocument {
  /// For a setting that gives a value its name.
  public func rename(_ setting: Setting, of id: String, to name: String) {
    let isSame = renaming?.node == id && renaming?.setting == setting.key
    let new =
      isSame
      ? renaming
      : Renaming(
        node: id, setting: setting.key, old: report.nodes[id]?.gives ?? [],
        users: flow.users(of: id, catalog: catalog, report: report))
    let before = flow
    set(setting, of: id, to: .string(name))
    if flow != before, let new, !new.users.isEmpty { renaming = new }
  }

  /// The others follow: one step back undoes both.
  public func renameUsers() async {
    guard let renaming else { return }
    await settle()
    guard renaming == self.renaming, let new = report.nodes[renaming.node]?.gives,
      new.count == renaming.old.count
    else { return }
    edit("Rename", key: "\(renaming.node).\(renaming.setting)") {
      $0.rename(renaming.old, to: new, in: renaming.users, catalog: catalog)
    }
    self.renaming = nil
  }
}
