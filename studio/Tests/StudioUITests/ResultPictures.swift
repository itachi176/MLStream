import AppKit
import FlowModel
import Foundation
import Testing

@testable import StudioUI

extension WindowTests {
  /// Pictures of the window after a test of cars and plates, with
  /// STUDIO_PICTURES.
  @MainActor
  @Suite(.serialized, .enabled(if: ProcessInfo.processInfo.environment["STUDIO_PICTURES"] != nil))
  struct ResultPictures {
    @Test func carsAndPlates() async throws {
      var flow = try Flow(
        text: String(
          contentsOf: repo.appending(path: "configs/flow_cars_plates.json"), encoding: .utf8))
      flow.set(
        "v", of: "cam",
        to: [.string(repo.appending(path: "samples/deepstream/sample_720p.mp4").path())])
      flow.arrange()
      let stage = try await Stage(flow)
      defer { stage.close() }
      let document = stage.document
      document.test.part.from = 5
      document.startTest()
      try await stage.rest(200)
      try stage.picture("run-going")
      await document.test.task?.value
      document.test.current = 40
      try await stage.rest(400)
      try stage.picture("run-closed")
      for id in [
        "cam", "car", "track", "gate", "count", "cut", "plate", "wide", "ok", "best", "save",
      ] {
        document.choose(id)
        try await stage.rest(400)
        try stage.picture("run-\(id)")
      }
      document.choose("gate")
      document.test.chosen = document.test.result(of: "gate")?.output.first
      for format in [TestRun.Format.table, .json] {
        document.test.format = format
        try await stage.rest(400)
        try stage.picture("run-gate-\(format.rawValue)")
      }
      document.test.format = .image
      let height = stage.window.contentView!.bounds.height
      try await stage.click(stage.inWindow(CGPoint(x: 1399, y: height - 239)))
      try await stage.rest(900)
      let sheet = try #require(stage.window.attachedSheet)
      try stage.picture("run-large", of: sheet)
      stage.window.endSheet(sheet)
      try await stage.rest(600)
      try stage.picture("run-after-large")
      document.edit("x") { $0.set("name", of: "gate", to: "Door") }
      try await stage.rest(400)
      try stage.picture("run-old")
    }
  }
}
