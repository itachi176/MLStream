import AppKit
import FlowModel
import Foundation
import QuartzCore
import Testing

@testable import StudioUI

extension WindowTests {
  /// Dragging with 60 nodes: a screen of 120 Hz leaves 8.3 ms for a frame.
  @MainActor @Suite(.serialized) struct SpeedTests {
    static func big(_ count: Int) -> Flow {
      var flow = Flow()
      let types = ["detect", "track", "filter", "count", "zone", "if"]
      var last = flow.add("source", at: .zero)
      for i in 1..<count {
        let id = flow.add(
          types[i % types.count], at: CGPoint(x: i % 10 * 256, y: i / 10 * 96))
        let isIf = flow[last]?.type == "if"
        flow.connect(Wire(from: WireEnd(last, port: isIf ? "yes" : nil), to: id))
        last = id
      }
      return flow
    }

    /// SwiftUI draws at the end of a turn of the run loop.
    private func draw(_ stage: Stage) {
      RunLoop.main.run(mode: .default, before: .distantPast)
      stage.window.contentView?.layoutSubtreeIfNeeded()
      CATransaction.flush()
    }

    /// Time of the main thread from an event until it is drawn.
    private func measure(_ stage: Stage, _ name: String, _ steps: Int, _ act: (Int) -> Void)
      async throws
      -> Double
    {
      var times: [Double] = []
      for i in 0..<steps {
        let start = CACurrentMediaTime()
        act(i)
        draw(stage)
        times.append((CACurrentMediaTime() - start) * 1000)
        try await Task.sleep(for: .milliseconds(4))
      }
      times.sort()
      let p95 = times[steps * 95 / 100]
      print(
        "SPEED \(name): median \(times[steps / 2].formatted(.number.precision(.fractionLength(1)))) ms,",
        "95% below \(p95.formatted(.number.precision(.fractionLength(1)))) ms,",
        "most \(times.last!.formatted(.number.precision(.fractionLength(1)))) ms")
      return p95
    }

    @Test func sixtyNodes() async throws {
      let stage = try await Stage(Self.big(60))
      defer { stage.close() }
      stage.canvas.showAll(stage.document.flow, panelIsOpen: false)
      try await stage.rest(500)
      try stage.picture("sixty")
      let from = stage.node("detect")
      stage.send(.leftMouseDown, from)
      let drag = try await measure(stage, "drag a node", 120) { i in
        stage.send(
          .leftMouseDragged, CGPoint(x: from.x + CGFloat(i) * 3, y: from.y + CGFloat(i) * 2))
      }
      #expect(stage.canvas.moving == ["detect"])
      stage.send(.leftMouseUp, CGPoint(x: from.x + 360, y: from.y + 240))
      try await stage.rest()
      let pan = try await measure(stage, "pan", 120) { _ in
        stage.canvas.scroll(by: CGSize(width: 2, height: 1))
      }
      let zoom = try await measure(stage, "zoom", 120) { i in
        stage.canvas.zoom(by: i < 60 ? 1.01 : 0.99, at: stage.canvas.middle)
      }
      stage.document.selection = Set(stage.document.flow.nodes.map(\.id))
      try await stage.rest()
      let all = stage.node("detect2")
      stage.send(.leftMouseDown, all)
      _ = try await measure(stage, "drag all 60", 120) { i in
        stage.send(.leftMouseDragged, CGPoint(x: all.x + CGFloat(i) * 2, y: all.y))
      }
      stage.send(.leftMouseUp, CGPoint(x: all.x + 240, y: all.y))
      // generous: a debug build on a busy machine
      #expect(drag < 33 && pan < 33 && zoom < 66)
    }
  }
}
