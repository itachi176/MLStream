import AppKit
import FlowEngine
import FlowModel

/// The button next to an issue.
extension FlowDocument {
  /// nil: there is nothing that a click can do here.
  func label(of fix: Fix, for issue: Issue) -> String? {
    if let part = part(of: fix, issue) {
      let say = { (v: Double) in v.short }
      return "Test \(say(part.from)) to \(say(part.to)) s"
    }
    let name = { (type: String) in self.catalog[type]?.title ?? type }
    return switch fix {
    case .value(_, let value, let say):
      value == nil ? "Use the default" : "Use \(say ?? value?.text ?? "")"
    case .addBefore(let type, _), .addAfter(let type, _), .addSource(let type): "Add \(name(type))"
    case .removeNode(let id): "Delete \(title(of: id))"
    case .removeWire: "Remove wire"
    case .connect(let wire): "Connect to \(title(of: wire.from.node))"
    case .turnOn(let id): "Turn on \(title(of: id))"
    case .show: "Show me"
    case .chooseFile: "Choose a file"
    case .makeFolder: "Make this folder"
    case .again: "Try again"
    case .password: "Enter password"
    case .guide(let about, _): catalog.guides[about].map { _ in "Show me how" }
    }
  }

  /// The piece of the video is not a setting of a node.
  private func part(of fix: Fix, _ issue: Issue) -> TestPart? {
    guard issue.code == "test-range", case .value(_, let value, _) = fix,
      let ends = value?.arrayValue?.compactMap(\.doubleValue), ends.count == 2, ends[1] > ends[0]
    else { return nil }
    return TestPart(source: test.part.source, from: ends[0], seconds: ends[1] - ends[0])
  }

  func apply(_ fix: Fix, of issue: Issue) {
    if let part = part(of: fix, issue) {
      test.part = part
      return startTest()
    }
    switch fix {
    case .again: startTest()
    case .show(let setting, _):
      if let node = issue.node { choose(node, setting: setting) }
    case .chooseFile(let setting, let old, _):
      if let node = issue.node, let url = FilePanels.chooseFile(
        like: old, kind: FilePanels.kind(of: self.setting(setting, of: node)), in: folder)
      {
        replaceFile(old, with: url, setting: setting, of: node)
      }
    case .password(let source):
      if let node = issue.node {
        choose(node, setting: issue.setting ?? cameraSetting(of: node))
        askedPassword = (node, source ?? issue.source ?? 0)
      }
    case .makeFolder(let path):
      do { try Folders.make(path) } catch {
        problem = AppIssue(.folderFailed, error.localizedDescription)
      }
      look()
    case .guide(let about, let run):
      guide = catalog.guides[about].map { ShownGuide(guide: $0.with(run), issue: issue) }
    default:
      var shown: String?
      edit(label(of: fix, for: issue) ?? "Repair") { shown = $0.apply(fix, to: issue.node, catalog: catalog) }
      if let shown, flow[shown] != nil { choose(shown) }
    }
  }

  private func cameraSetting(of id: String) -> String? {
    flow[id].flatMap { catalog[$0.type]?.settings.first { $0.editor == "cameras" }?.key }
  }

  func setting(_ key: String, of id: String) -> Setting? {
    flow[id].flatMap { catalog[$0.type]?.settings.first { $0.key == key } }
  }

  /// `old` is a path in the setting, which may hold many.
  func replaceFile(_ old: String?, with url: URL, setting key: String, of id: String) {
    let path = FilePaths.short(url, from: folder)
    edit("Choose File") { flow in
      let now = flow[id]?.settings[key]
      if let old, let now, now.replacing(old, with: path) != now {
        flow.set(key, of: id, to: now.replacing(old, with: path))
      } else if setting(key, of: id)?.editor == "files" {
        flow.set(key, of: id, to: .array((now?.arrayValue ?? []) + [.string(path)]))
      } else {
        flow.set(key, of: id, to: .string(path))
      }
    }
  }

  /// To the node and the setting.
  func go(to issue: Issue) {
    if let node = issue.node, flow[node] != nil { choose(node, setting: issue.setting) }
  }
}
