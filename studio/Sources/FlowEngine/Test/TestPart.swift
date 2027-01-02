/// Which piece of which video a test runs. Of a camera: from now on, as long as
/// the piece is.
public struct TestPart: Sendable, Equatable {
  /// Its number in the list of Source.
  public var source: Int
  public var from: Double
  public var seconds: Double

  public init(source: Int = 0, from: Double = 0, seconds: Double = 2) {
    self.source = source
    self.from = from
    self.seconds = seconds
  }

  public var to: Double { from + seconds }
}
