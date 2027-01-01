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
  /// Runs a flow without errors on a piece of one video and writes down what
  /// goes into and out of each node. Nothing is saved or sent. `progress`: how
  /// many images so far. When the task is cancelled, what is there by then.
  func test(
    _ flow: Flow, folder: URL, part: TestPart,
    progress: @escaping @MainActor @Sendable (Int) -> Void
  ) async -> TestResult
  /// Runs a whole flow without errors, as it will be used: Save writes and Send
  /// sends. The pictures of Show come to the screen.
  func play(_ flow: Flow, folder: URL, on screen: PlayScreen) -> any Player
  /// Of the cameras. Used from the next start on.
  var passwords: any PasswordStore { get }
}

extension Engine {
  /// The flow up to the nodes that have errors, for a test of one video. nil:
  /// nothing of it can run. `problem` is the first error.
  public func partThatWorks(of flow: Flow, folder: URL, source: Int) async -> (
    part: Flow?, problem: Issue?
  ) {
    var part = flow
    var first: Issue?
    while true {
      let errors = await look(at: part, folder: folder).issues.filter {
        // another video may be missing
        !$0.isWarning && ($0.source == nil || $0.source == source)
      }
      guard let error = errors.first else { return (part.nodes.isEmpty ? nil : part, first) }
      if first == nil {
        let order = flow.inOrder
        let place = { (issue: Issue) in issue.node.flatMap(order.firstIndex) ?? 0 }
        first = errors.min { place($0) < place($1) } ?? error
      }
      let wrong = Set(errors.compactMap(\.node))
      let left = part.without(wrong)
      // an error about the whole flow
      guard left.nodes.count < part.nodes.count else { return (nil, first) }
      part = left
    }
  }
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
