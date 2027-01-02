import FlowModel
import Foundation

/// What a running flow says, in this order: started, anything, ended.
public enum PlayEvent: Sendable, Equatable {
  case started
  case stats(PlayStats)
  case issue(Issue)
  case did(PlayDone)
  /// The last one.
  case ended(End)

  public enum End: Sendable, Equatable {
    /// The videos are over.
    case done
    case stopped
    /// The last issue says why.
    case error
    case host(HostProblem)
  }
}

/// How fast it is, every second.
public struct PlayStats: Sendable, Equatable {
  /// For each video or camera: images in the last second, and since the start.
  public var perSecond: [Double]
  public var images: [Int]
  /// Cameras: how old the pictures are when they are done, in seconds.
  public var delay: Double?
  /// Milliseconds of each node for one image of every video.
  public var times: [String: Double]

  public init(
    perSecond: [Double] = [], images: [Int] = [], delay: Double? = nil,
    times: [String: Double] = [:]
  ) {
    self.perSecond = perSecond
    self.images = images
    self.delay = delay
    self.times = times
  }

  init(_ o: JSONObject) {
    let numbers = { (key: String) in o[key]?.arrayValue?.compactMap(\.doubleValue) ?? [] }
    self.init(
      perSecond: numbers("fps"), images: numbers("images").map { Int($0) },
      delay: o["delay"]?.doubleValue,
      times: Dictionary(
        uniqueKeysWithValues: o["ms"]?.objectValue?.pairs.compactMap { pair in
          pair.value.doubleValue.map { (pair.key, $0) }
        } ?? []))
  }
}

/// What Save or Send has done since the start.
public struct PlayDone: Sendable, Equatable {
  public let node: String
  public let count: Int
  /// Of Save.
  public let file: URL?
  /// Of Send.
  public let address: String?
  /// The newest ones, as they were written.
  public let rows: [JSONObject]

  init?(_ o: JSONObject) {
    guard let node = o["node"]?.stringValue else { return nil }
    self.node = node
    count = o["count"]?.doubleValue.map { Int($0) } ?? 0
    file = o["file"]?.stringValue.map { URL(filePath: $0) }
    address = o["to"]?.stringValue
    rows = o["rows"]?.arrayValue?.compactMap(\.objectValue) ?? []
  }
}
