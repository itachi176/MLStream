import FlowModel

/// A flow that runs in a process of its own. It ends when nobody holds it.
public protocol Player: Sendable {
  /// For one reader. Ends after `ended`.
  var events: AsyncStream<PlayEvent> { get }
  /// Other settings for a node; null: the default again.
  func set(_ node: String, _ settings: JSONObject) async -> SetAnswer
  /// Lets the images on their way finish and closes the files.
  func stop() async
}

public enum SetAnswer: Sendable, Equatable {
  /// It works with them now.
  case used
  /// Only after the next start.
  case later
  /// The flow would have an error with them.
  case refused(String)
}
