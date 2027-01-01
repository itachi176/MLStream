import FlowModel
import Foundation
import Testing

@testable import StudioUI

/// How much the app itself needs while flows run. With STUDIO_MEASURE: how many
/// seconds; STUDIO_FLOW: the file of the flow. Build it with -c release.
private let seconds = ProcessInfo.processInfo.environment["STUDIO_MEASURE"].flatMap(Double.init)

extension WindowTests {
  @MainActor @Suite(.enabled(if: seconds != nil))
  struct PlayMeasure {
    @Test func liveFlow() async throws {
      let file = try #require(ProcessInfo.processInfo.environment["STUDIO_FLOW"])
      let stage = try await Stage(file: URL(filePath: file))
      defer { stage.close() }
      let play = stage.document.play
      stage.document.startPlay()
      for _ in 0..<1000 where play.stats.images.first ?? 0 < 60 {
        try await Task.sleep(for: .milliseconds(50))
      }
      try await Task.sleep(for: .seconds(3))
      let end = ContinuousClock.now + .seconds(seconds!)
      let start = (Self.cpu, ContinuousClock.now, play.stats.images.reduce(0, +), play.screen.count)
      var last = ContinuousClock.now - .seconds(60)
      while .now < end, play.isRunning {
        try await Task.sleep(for: .seconds(1))
        if .now - last > .seconds(60) {
          last = .now
          print("MEASURE \(play.seconds) s, app \(Self.memory / 1_000_000) MB, ms \(play.time?.used ?? 0)")
        }
      }
      let wall = Double((ContinuousClock.now - start.1).components.seconds)
      print(
        "MEASURE app \(((Self.cpu - start.0) / wall * 100).plain(1)) % of a core,",
        "\((Double(play.stats.images.reduce(0, +) - start.2) / wall).plain(1)) images/s,",
        "\((Double(play.screen.count - start.3) / wall).plain(1)) pictures/s, ms",
        play.stats.times, play.problems.map(\.issue.text))
      #expect(play.isRunning)
      stage.document.stopPlay()
      while play.isRunning { try await Task.sleep(for: .milliseconds(50)) }
    }

    /// Seconds of this process.
    private static var cpu: Double {
      var use = rusage()
      getrusage(RUSAGE_SELF, &use)
      let seconds = { (t: timeval) in Double(t.tv_sec) + Double(t.tv_usec) / 1e6 }
      return seconds(use.ru_utime) + seconds(use.ru_stime)
    }

    /// What the system counts for it, as in Activity Monitor.
    private static var memory: UInt64 {
      var info = rusage_info_v4()
      _ = withUnsafeMutablePointer(to: &info) {
        $0.withMemoryRebound(to: rusage_info_t?.self, capacity: 1) {
          proc_pid_rusage(getpid(), RUSAGE_INFO_V4, $0)
        }
      }
      return info.ri_phys_footprint
    }
  }
}
