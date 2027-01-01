import CMLFlow
import FlowModel
import Foundation
import Synchronization

/// Collects what comes from mlstream-host while a test runs, from two threads:
/// rows from one, pictures from the other.
final class TestLog: Sendable {
  private struct State {
    /// By number of the command; the last ones of an old test may still come.
    var runs: [Int: Run] = [:]
    var heard = ContinuousClock.now
  }

  fileprivate struct Run {
    var images: [Int: TestImage] = [:]
    var issues: [Issue] = []
    var hasEnded = false
    /// All pictures that came, also those that were not kept.
    var pictures = 0
    var bytes = 0
    /// Only each n-th picture is kept.
    var step = 1
  }

  private let state = Mutex(State())
  /// Bytes of pictures that one test may keep.
  private let room: Int

  init(room: Int) { self.room = room }

  func clear() { state.withLock { $0 = State() } }

  // MARK: From the host

  func take(_ event: JSONObject) {
    guard let run = event["run"]?.doubleValue.map({ Int($0) }) else { return }
    let result = event["is"]?.stringValue == "rows" ? NodeResult(event) : nil
    state.withLock { state in
      state.heard = .now
      switch event["is"]?.stringValue {
      case "rows":
        guard let node = event["node"]?.stringValue, let result,
          let number = event["image"]?.doubleValue.map({ Int($0) })
        else { return }
        state.runs[run, default: Run()].images[number, default: TestImage(number: number)]
          .take(result, of: node, at: event["video_time"]?.doubleValue)
      case "issue":
        if let issue = Issue(event) { state.runs[run, default: Run()].issues.append(issue) }
      case "ended": state.runs[run, default: Run()].hasEnded = true
      default: break
      }
    }
  }

  func take(_ picture: PictureReceiver.Picture) {
    guard Int(picture.about.kind) == Int(ML_PICTURE_FRAME.rawValue) else { return }
    let about = picture.about
    let new = VideoPicture(
      buffer: picture.buffer, size: CGSize(width: Int(about.width), height: Int(about.height)))
    state.withLock { state in
      state.heard = .now
      state.runs[Int(about.run), default: Run()].keep(
        new, number: Int(about.image), time: about.video_time, room: room)
    }
  }

  // MARK: For the test

  struct Progress {
    let images: Int
    let hasEnded: Bool
    /// Every image with rows has its picture.
    let isComplete: Bool
    let silence: Duration
  }

  func progress(_ run: Int) -> Progress {
    state.withLock { state in
      let now = state.runs[run] ?? Run()
      return Progress(
        images: now.images.count, hasEnded: now.hasEnded,
        isComplete: now.pictures >= now.images.count,
        silence: .now - state.heard)
    }
  }

  func result(_ run: Int) -> TestResult {
    state.withLock { state in
      let run = state.runs[run] ?? Run()
      return TestResult(
        images: run.images.values.filter { !$0.nodes.isEmpty }.sorted { $0.number < $1.number },
        issues: run.issues)
    }
  }
}

extension TestLog.Run {
  /// When there is no more room, every second one goes, and so on.
  fileprivate mutating func keep(_ picture: VideoPicture, number: Int, time: Double, room: Int) {
    pictures += 1
    images[number, default: TestImage(number: number)].time = time < 0 ? nil : time
    guard number % step == 0 else { return }
    while bytes + picture.bytes > room, step < 1 << 20 {
      step *= 2
      for (i, image) in images where i % step != 0 {
        bytes -= image.picture?.bytes ?? 0
        images[i]?.picture = nil
      }
    }
    guard number % step == 0 else { return }
    images[number]?.picture = picture
    bytes += picture.bytes
  }
}

extension TestImage {
  fileprivate mutating func take(_ result: NodeResult, of node: String, at time: Double?) {
    self.time = self.time ?? time
    if nodes[node] == nil { nodes[node] = result } else { nodes[node]?.add(result) }
  }
}
