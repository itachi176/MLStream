import CoreVideo
import FlowModel
import Foundation
import VideoToolbox

/// What a test found out.
public struct TestResult: Sendable {
  /// In the order of the video.
  public var images: [TestImage]
  /// What went wrong while it ran.
  public var issues: [Issue]
  /// The other process is gone, or never came.
  public var problem: HostProblem?

  public init(images: [TestImage] = [], issues: [Issue] = [], problem: HostProblem? = nil) {
    self.images = images
    self.issues = issues
    self.problem = problem
  }
}

/// One image of the video, and what each node made of it.
public struct TestImage: Sendable, Identifiable {
  public var id: Int { number }
  public let number: Int
  /// Seconds in the video; nil: unknown.
  public var time: Double?
  /// nil: there was no more room for it.
  public var picture: VideoPicture?
  /// By the id of the node. A node that the image did not reach is not there.
  public var nodes: [String: NodeResult]

  public init(
    number: Int, time: Double? = nil, picture: VideoPicture? = nil,
    nodes: [String: NodeResult] = [:]
  ) {
    self.number = number
    self.time = time
    self.picture = picture
    self.nodes = nodes
  }
}

/// A picture of the video with nothing drawn on it. Nobody writes to it.
public struct VideoPicture: @unchecked Sendable {
  public let buffer: CVPixelBuffer
  /// Of the video: what boxes are made for. The picture can have another one.
  public let size: CGSize
  /// To draw it. Its colours are worked out only when it is drawn.
  public let image: CGImage?

  public init(buffer: CVPixelBuffer, size: CGSize) {
    self.buffer = buffer
    self.size = size
    var image: CGImage?
    VTCreateCGImageFromCVPixelBuffer(buffer, options: nil, imageOut: &image)
    self.image = image
  }

  public var bytes: Int { CVPixelBufferGetDataSize(buffer) }
}

/// What went into a node and came out of it, for one image.
public struct NodeResult: Sendable, Equatable {
  public var input: [Row]
  public var output: [Row]
  /// About the whole image.
  public var values: JSONObject
  /// The way out that the image took, for a node with more than one.
  public var port: String?
  /// False: the model skipped this image.
  public var ran: Bool
  /// Where the next model looks.
  public var cuts: [CGRect]

  public init(
    input: [Row] = [], output: [Row] = [], values: JSONObject = JSONObject(), port: String? = nil,
    ran: Bool = true, cuts: [CGRect] = []
  ) {
    self.input = input
    self.output = output
    self.values = values
    self.port = port
    self.ran = ran
    self.cuts = cuts
  }

  init(_ o: JSONObject) {
    let list = { (key: String) in o[key]?.arrayValue ?? [] }
    self.init(
      input: list("in").compactMap(Row.init), output: list("out").compactMap(Row.init),
      values: o["values"]?.objectValue ?? JSONObject(), port: o["port"]?.stringValue,
      ran: o["ran"]?.boolValue ?? true, cuts: list("cut").compactMap(CGRect.init))
  }

  /// Results that come after the last image, such as those of Best.
  mutating func add(_ late: NodeResult) {
    input += late.input
    output += late.output
    cuts += late.cuts
    for (key, value) in late.values.pairs { values[key] = value }
    port = port ?? late.port
  }
}

/// A thing in an image.
public struct Row: Sendable, Equatable {
  /// As the engine wrote it.
  public let json: JSONObject
  public let name: String
  /// From Track.
  public let number: Int?
  public let box: CGRect

  public init?(_ json: JSONValue) {
    guard let o = json.objectValue else { return nil }
    self.json = o
    name = o["name"]?.stringValue ?? ""
    number = o["id"]?.doubleValue.map { Int($0) }
    box = o["box"].flatMap(CGRect.init) ?? .zero
  }

  /// The same thing, maybe in another image.
  public func isSame(_ other: Row) -> Bool {
    if let number, let n = other.number { return number == n && name == other.name }
    return name == other.name && box == other.box
  }

  /// Where it stands: the middle of its lower edge.
  public var feet: CGPoint { CGPoint(x: box.midX, y: box.maxY) }

  /// By the names that Filter and If use.
  public func value(_ name: String) -> JSONValue? {
    switch name {
    case "x": .number(box.minX)
    case "y": .number(box.minY)
    case "width": .number(box.width)
    case "height": .number(box.height)
    default: json[name]
    }
  }
}

extension CGRect {
  /// [x, y, width, height]
  init?(_ json: JSONValue) {
    guard let n = json.arrayValue?.compactMap(\.doubleValue), n.count == 4 else { return nil }
    self.init(x: n[0], y: n[1], width: n[2], height: n[3])
  }
}
