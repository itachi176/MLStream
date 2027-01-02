import FlowEngine
import FlowModel

/// The grey line in a node: its most telling setting.
extension NodeType {
  public func summary(of node: Node) -> String {
    guard let first = settings.first(where: { $0.isUsed(by: node, of: self) && !$0.isMore })
    else { return say }
    // "Files": better which files
    if case .pick = first.kind,
      let more = settings.first(where: {
        $0.key != first.key && $0.editor != nil && !$0.isPlace && $0.dependsOn(first)
          && uses($0, in: node)
      }), let text = more.summary(in: node)
    {
      return text
    }
    if first.isPlace, let name = settings.first(where: { $0.editor == "name" }),
      let text = name.summary(in: node)
    {
      return text
    }
    for setting in settings where !setting.isMore && !setting.isSwitchOrNumber && uses(setting, in: node) {
      if let text = setting.summary(in: node) { return text }
    }
    return say
  }
}

extension Setting {
  fileprivate func isUsed(by node: Node, of type: NodeType) -> Bool { type.uses(self, in: node) }

  /// A line or an area: numbers that say nothing in words.
  fileprivate var isPlace: Bool { ["line", "area", "box"].contains(editor) }

  fileprivate var isSwitchOrNumber: Bool {
    switch kind {
    case .on, .number: true
    default: false
    }
  }

  /// nil: nothing that fits on a line.
  func summary(in node: Node) -> String? {
    let value = value(in: node)
    switch kind {
    case .pick(let options):
      return options.first { $0.value == value.stringValue }?.label ?? value.stringValue
    case .number, .on: return nil
    case .text, .json: break
    }
    if editor == "code" || isPlace { return nil }
    if editor == "rules" { return value.arrayValue.flatMap(Self.sayRules) }
    let words =
      editor == "cameras"
      ? value.cameraList.map(\.address)
      : value.arrayValue?.compactMap(\.stringValue) ?? [value.stringValue].compactMap(\.self)
    let names = words.filter { !$0.isEmpty }.map {
      switch editor {
      case "files", "model", "save": String($0.split(separator: "/").last ?? "")
      case "cameras": CameraAddress($0)?.host ?? $0
      default: $0
      }
    }
    guard let first = names.first else { return nil }
    return names.count > 2 ? "\(first) and \(names.count - 1) more" : names.joined(separator: ", ")
  }

  private static func sayRules(_ rules: [JSONValue]) -> String? {
    guard let rule = rules.first?.objectValue, let what = rule["f"]?.stringValue else { return nil }
    let op = ["like": "looks like", ">=": "≥", "<=": "≤", "!=": "≠"]
    let sign = rule["op"]?.stringValue ?? ""
    let to = rule["v"]?.stringValue ?? rule["v"]?.text ?? ""
    return "\(what) \(op[sign] ?? sign) \(to)" + (rules.count > 1 ? " +\(rules.count - 1)" : "")
  }
}
