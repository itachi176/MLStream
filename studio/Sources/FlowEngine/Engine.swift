import FlowModel
import Foundation

/// What the screens need from the engine. All of it may take time, so nothing
/// here runs on the main thread.
public protocol Engine: Sendable {
  /// Every node, setting and kind of issue there is.
  func catalog() async throws -> Catalog
  /// What is wrong with a flow, and what its nodes can choose from. Paths in it
  /// begin in `folder`.
  func look(at flow: Flow, folder: URL) async -> FlowReport
}

public struct FlowReport: Sendable, Equatable {
  public var issues: [Issue]
  /// By the id of the node; empty when the engine could not read the flow.
  public var nodes: [String: NodeReport]

  public init(issues: [Issue] = [], nodes: [String: NodeReport] = [:]) {
    self.issues = issues
    self.nodes = nodes
  }
}

/// What there is for a node: "things", "id", "text", as in `NodeType.needs`.
public struct NodeReport: Sendable, Equatable {
  public var before: Set<String>
  public var after: Set<String>

  public init(before: Set<String> = [], after: Set<String> = []) {
    self.before = before
    self.after = after
  }

  init(_ o: JSONObject) {
    let list = { (key: String) in
      Set(o[key]?.arrayValue?.compactMap(\.stringValue) ?? [])
    }
    self.init(before: list("before"), after: list("after"))
  }
}
