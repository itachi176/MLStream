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
  /// One picture of a video or camera, at about this second of a video.
  func still(of video: Video, at second: Double) async throws(StillProblem) -> Still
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
