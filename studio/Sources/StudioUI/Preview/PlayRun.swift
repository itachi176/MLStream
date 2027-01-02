import FlowEngine
import FlowModel
import Foundation
import Observation

/// The flow as it runs, or as it ran the last time.
@MainActor @Observable
final class PlayRun {
  enum State { case idle, starting, running, stopping }

  /// The same problem many times is one.
  struct Problem: Identifiable {
    var id: String { "\(issue.code) \(issue.node ?? "") \(issue.source ?? -1) \(text)" }
    var issue: Issue
    var count = 1
    /// `failed` can be anything.
    fileprivate var text: String { issue.code == "failed" ? issue.text : "" }
    /// When it was said last, and how many images there were.
    fileprivate var second: Int
    fileprivate var images: [Int]
  }

  private(set) var state = State.idle
  private(set) var stats = PlayStats()
  /// How long it has been running.
  private(set) var seconds = 0
  private(set) var problems: [Problem] = []
  /// By node: what Save and Send have done.
  private(set) var done: [String: PlayDone] = [:]
  /// nil: it is running, or has never run.
  private(set) var ended: PlayEvent.End?
  /// The flow as the engine has it now.
  private(set) var told: Flow?
  /// Where its files are.
  private(set) var folder: URL?
  /// Something waits for the next start.
  var needsRestart = false
  let screen = PlayScreen()

  @ObservationIgnored private(set) var player: (any Player)?
  @ObservationIgnored var reading: Task<Void, Never>?
  @ObservationIgnored var telling: Task<Void, Never>?
  /// Nodes whose new settings cannot be used in this flow.
  @ObservationIgnored var refused: (flow: Flow, nodes: Set<String>)?
  @ObservationIgnored private var began = ContinuousClock.now

  var isRunning: Bool { state != .idle }
  var hasRun: Bool { told != nil }

  /// Milliseconds of all nodes for an image, and the time until the next one.
  var time: (used: Double, room: Double?)? {
    let used = stats.times.values.reduce(0, +)
    guard used > 0 else { return nil }
    return (used, stats.perSecond.max().flatMap { $0 > 0 ? 1000 / $0 : nil })
  }

  // MARK: Start and end

  func begin() {
    state = .starting
    stats = PlayStats()
    seconds = 0
    problems = []
    done = [:]
    ended = nil
    needsRestart = false
    refused = nil
    screen.clear()
  }

  func play(_ flow: Flow, in folder: URL, with player: any Player) {
    (told, self.folder, self.player) = (flow, folder, player)
  }

  /// It was not started after all.
  func cancel() {
    state = .idle
    player = nil
  }

  func willStop() { if isRunning { state = .stopping } }

  // MARK: What it says

  func take(_ event: PlayEvent) {
    switch event {
    case .started:
      if state == .starting { state = .running }
      began = .now
    case .stats(let new):
      stats = new
      seconds = Int((.now - began).components.seconds)
      problems.removeAll(where: isOver)
    case .issue(let issue): add(issue)
    case .did(let what):
      done[what.node] = what
      // it works again
      problems.removeAll {
        $0.issue.isWarning && $0.issue.node == what.node && $0.issue.code == "send-failed"
      }
    case .ended(let why):
      ended = why
      state = .idle
      player = nil
      needsRestart = false
      if why != .error { problems.removeAll { $0.issue.source != nil && $0.issue.isWarning } }
    }
  }

  private func add(_ issue: Issue) {
    var new = Problem(issue: issue, second: seconds, images: stats.images)
    if let i = problems.firstIndex(where: { $0.id == new.id }) {
      new.count = problems[i].count + 1
      problems[i] = new
    } else {
      problems.append(new)
    }
  }

  /// Images come again, or it has not been said for long.
  private func isOver(_ problem: Problem) -> Bool {
    guard problem.issue.isWarning else { return false }
    let before = { (i: Int) in problem.images.indices.contains(i) ? problem.images[i] : 0 }
    if let source = problem.issue.source {
      return stats.images.indices.contains(source) && stats.images[source] > before(source)
    }
    if problem.issue.code == "stuck" {
      return stats.images.indices.contains { stats.images[$0] > before($0) }
    }
    return problem.count > 1 && seconds - problem.second > 30
  }

  // MARK: Changes

  func told(_ settings: JSONObject, of node: String) { told?[node]?.settings = settings }
}
