import CoreGraphics
import FlowEngine
import FlowModel
import Foundation
import Observation

/// The last test of a flow: what it found, and which image of it is shown.
@MainActor @Observable
final class TestRun {
  enum State: Equatable {
    case idle
    /// Images so far; none while models are loaded.
    case running(Int)
    case stopping
  }

  enum Format: String, CaseIterable {
    case image = "Image"
    case table = "Table"
    case json = "JSON"
  }

  /// What the next test runs.
  var part = TestPart()
  private(set) var state = State.idle
  private(set) var images: [TestImage] = []
  /// The whole flow as it was then, and the part of it that could run.
  private(set) var tested: Flow?
  private(set) var ran: Flow?
  /// Of the video that was tested.
  private(set) var source = 0
  /// Of the video, in pixels.
  private(set) var size = CGSize(width: 16, height: 9)
  /// Why the rest did not run.
  private(set) var left: Issue?
  /// What went wrong on the way.
  private(set) var issues: [Issue] = []
  private(set) var problem: AppIssue?
  private(set) var explanations: [Explanation] = []
  /// The flow has changed since then.
  var isOld = false
  /// Python code that nobody here has allowed yet.
  var asks: [Node] = []

  /// The shown image: all nodes show the same one.
  var current = 0
  var format = Format.image
  /// A row that was clicked: its box is marked in every picture.
  var chosen: Row?

  @ObservationIgnored var task: Task<Void, Never>?
  /// Closed while it was running: its results are not wanted.
  @ObservationIgnored var isDropped = false
  @ObservationIgnored private var tables: [String: RowTable] = [:]
  @ObservationIgnored private var ways: [String: Ways] = [:]

  var isRunning: Bool { state != .idle }
  /// There is something to show in the bar.
  var isShown: Bool {
    isRunning || !images.isEmpty || problem != nil || left != nil || !issues.isEmpty
  }

  // MARK: Changes

  func begin() {
    state = .running(0)
    problem = nil
    isDropped = false
  }

  func came(_ images: Int) {
    if case .running(let old) = state, old != images { state = .running(images) }
  }

  func willStop() { if isRunning { state = .stopping } }

  func end() { state = .idle }

  /// Nothing of the flow could run.
  func fail(_ issue: Issue?) {
    forget()
    left = issue
  }

  func take(
    _ result: TestResult, tested: Flow, ran: Flow, left: Issue?, explanations: [Explanation]
  ) {
    let time = image?.time
    let wasPart = source == part.source
    forget()
    images = result.images
    size = images.lazy.compactMap(\.picture).first?.size ?? size
    self.tested = tested
    self.ran = ran
    self.left = left
    self.explanations = explanations
    source = part.source
    issues = result.issues
    problem = result.problem.map { AppIssue($0) }
    // the same moment as before, to compare
    if wasPart, let time { current = images.lastIndex { ($0.time ?? 0) <= time + 0.001 } ?? 0 }
  }

  func forget() {
    images = []
    (tested, ran, left, problem) = (nil, nil, nil, nil)
    issues = []
    explanations = []
    current = 0
    chosen = nil
    isOld = false
    tables = [:]
    ways = [:]
  }

  /// Another flow needs the room.
  func forgetPictures() {
    for i in images.indices { images[i].picture = nil }
  }

  func step(_ way: Int) {
    current = min(max(current + way, 0), max(images.count - 1, 0))
  }

  // MARK: The shown image

  var image: TestImage? { images.indices.contains(current) ? images[current] : nil }

  /// The last one that was kept, and how long it is before the shown image.
  var picture: (picture: VideoPicture, before: Double)? {
    guard let image else { return nil }
    for i in stride(from: current, through: 0, by: -1) {
      if let picture = images[i].picture {
        return (picture, (image.time ?? 0) - (images[i].time ?? 0))
      }
    }
    return nil
  }

  func has(_ id: String) -> Bool { ran?[id] != nil }

  /// nil: it was not tested, or the image did not come to it.
  func result(of id: String) -> NodeResult? { image?.nodes[id] }

  /// The image went another way, or nowhere.
  func isPassedBy(_ id: String) -> Bool { has(id) && image != nil && result(of: id) == nil }

  // MARK: Of all images, made once

  enum Side: String { case input, output }

  func table(of id: String, _ side: Side) -> RowTable {
    let key = "\(side) \(id)"
    if let table = tables[key] { return table }
    let table = RowTable(images.compactMap { $0.nodes[id] }, side)
    tables[key] = table
    return table
  }

  func ways(of id: String) -> Ways {
    if let ways = ways[id] { return ways }
    let new = Ways(
      images.map { $0.nodes[id].map { $0.output.isEmpty ? $0.input : $0.output } ?? [] })
    ways[id] = new
    return new
  }
}
