import CoreGraphics
import Foundation

/// A video or a camera of a Source.
public enum Video: Sendable, Hashable {
  case file(URL)
  case camera(String)
}

public struct Still: Sendable {
  public let image: CGImage
  /// Of the video; the picture may be smaller.
  public let size: CGSize
  /// Seconds; nil for a camera.
  public let length: Double?

  public init(image: CGImage, size: CGSize, length: Double?) {
    self.image = image
    self.size = size
    self.length = length
  }
}

public enum StillProblem: Error, Sendable, Equatable {
  /// Something is wrong with the video or the camera.
  case issue(Issue)
  case host(HostProblem)
}

/// What can go wrong with the other process itself.
public enum HostProblem: Error, Sendable, Equatable {
  /// It is not where it should be, or does not start.
  case missing(String)
  case died
  case silent
  /// Made for another version of this app.
  case old
}
