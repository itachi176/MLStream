import FlowModel

/// What the engine can do, in its own words. The app has no list of its own.
public struct Catalog: Sendable, Equatable {
  public let nodes: [NodeType]
  public let issues: [String: IssueKind]
  public let guides: [String: Guide]

  public init(
    nodes: [NodeType], issues: [String: IssueKind] = [:], guides: [String: Guide] = [:]
  ) {
    self.nodes = nodes
    self.issues = issues
    self.guides = guides
  }

  public init?(_ json: JSONValue) {
    guard let o = json.objectValue, let nodes = o["nodes"]?.arrayValue else { return nil }
    self.init(
      nodes: nodes.compactMap(NodeType.init),
      issues: Dictionary(
        (o["issues"]?.arrayValue ?? []).compactMap(IssueKind.init).map { ($0.code, $0) },
        uniquingKeysWith: { a, _ in a }),
      guides: Dictionary(
        (o["guides"]?.arrayValue ?? []).compactMap(Guide.init).map { ($0.about, $0) },
        uniquingKeysWith: { a, _ in a }))
  }

  public subscript(type: String) -> NodeType? { nodes.first { $0.type == type } }

  /// "Model", "Rule", ... with the nodes that work. Groups that we do not know
  /// come last.
  public var groups: [(name: String, nodes: [NodeType])] {
    var names = ["Source", "Model", "Rule", "Image", "Code", "Output"]
      .filter { name in nodes.contains { $0.isReady && $0.group == name } }
    for node in nodes where node.isReady && !names.contains(node.group) { names.append(node.group) }
    return names.map { name in (name, nodes.filter { $0.isReady && $0.group == name }) }
  }
}

public struct NodeType: Sendable, Equatable, Identifiable {
  public var id: String { type }
  public let type: String
  public let title: String
  /// One sentence: what it does.
  public let say: String
  public let group: String
  public let isReady: Bool
  /// Shows, saves or sends.
  public let isOutput: Bool
  /// The pictures of a running flow come from it.
  public let isScreen: Bool
  /// "things", "id", "text": what must be there before it.
  public let needs: Set<String>
  /// Names of its outputs; empty: one without a name.
  public let ports: [String]
  public let settings: [Setting]

  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let type = o["type"]?.stringValue else { return nil }
    let list = { (key: String) in o[key]?.arrayValue?.compactMap(\.stringValue) ?? [] }
    self.type = type
    title = o["title"]?.stringValue ?? type
    say = o["say"]?.stringValue ?? ""
    group = o["group"]?.stringValue ?? "Other"
    isReady = o["ready"]?.boolValue ?? false
    isOutput = o["output"]?.boolValue ?? false
    isScreen = o["shows"]?.boolValue ?? false
    needs = Set(list("needs"))
    ports = list("ports")
    settings = o["settings"]?.arrayValue?.compactMap(Setting.init) ?? []
  }

  /// Where a wire from this node starts if nothing else is said.
  public var firstPort: String? { ports.first }
}

public struct IssueKind: Sendable, Equatable {
  public let code: String
  public let title: String
  public let help: String

  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let code = o["code"]?.stringValue else { return nil }
    self.code = code
    title = o["title"]?.stringValue ?? code
    help = o["help"]?.stringValue ?? ""
  }
}
