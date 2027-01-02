import AppKit
import FlowEngine
import FlowModel
import Foundation
import QuartzCore
import Testing

@testable import StudioUI

private let video = repo.appending(path: "samples/deepstream/sample_720p.mp4")
private let hasVideo = FileManager.default.fileExists(atPath: video.path())

extension WindowTests {
  /// The Test button and what it shows, with the real engine and real models.
  @MainActor @Suite(.serialized, .enabled(if: hasVideo), .timeLimit(.minutes(3)))
  struct ResultTests {
    /// Source, cars, ids, a line and a filter.
    private func flow(look: String = "car", line: String = "[0.2, 0.6], [1, 0.6]", width: Int = 60)
      throws -> Flow
    {
      var flow = try Flow(
        text: """
          {"version": 1, "nodes": [
            {"id": "in", "type": "source", "set": {"v": [\(JSONValue.string(video.path()).text)]}},
            {"id": "car", "type": "detect", "set": {"m": "deim", "look": ["\(look)"]}},
            {"id": "ids", "type": "track"},
            {"id": "gate", "type": "line", "set": {"name": "Gate", "at": {"*": [\(line)]}}},
            {"id": "wide", "type": "filter", "set": {"if": [{"f": "width", "op": ">=", "v": \(width)}]}},
            {"id": "show", "type": "show"}],
           "wires": [["in", "car"], ["car", "ids"], ["ids", "gate"], ["gate", "wide"], ["wide", "show"]]}
          """)
      flow.arrange()
      return flow
    }

    private func tested(_ flow: Flow, from: Double = 5) async throws -> Stage {
      let stage = try await Stage(flow)
      stage.document.test.part.from = from
      stage.document.startTest()
      await stage.document.test.task?.value
      try await stage.rest()
      return stage
    }

    // MARK: Why nothing came out

    @Test func saysWhatWasNotFound() async throws {
      let stage = try await tested(try flow(look: "giraffe"))
      defer { stage.close() }
      let test = stage.document.test
      #expect(test.images.count == 60)
      let said = try #require(test.explanations.first)
      #expect(said.node == "car" && said.setting == "look")
      #expect(said.text == "No giraffe was found in these 60 images.")
      #expect(said.help == "Try a lower score, or look for other things.")
      // nodes after it have nothing to say
      #expect(test.explanations.count == 1, "\(test.explanations)")
    }

    @Test func saysWhatDidNotPass() async throws {
      let stage = try await tested(try flow(width: 5000))
      defer { stage.close() }
      let test = stage.document.test
      let widths = test.images.flatMap { $0.nodes["wide"]?.input ?? [] }
        .compactMap { $0.value("width")?.doubleValue }
      let said = try #require(test.explanations.first)
      #expect(said.node == "wide" && said.setting == "if")
      #expect(said.text == "\(widths.count) boxes came in, 0 passed.")
      #expect(
        said.help
          == "width is at least 5000: here it was \(Int(widths.min()!)) to \(Int(widths.max()!)).")
      try stage.picture("why-filter")
    }

    @Test func saysThatNothingCrossed() async throws {
      let stage = try await tested(try flow(line: "[0.01, 0.01], [0.05, 0.01]"))
      defer { stage.close() }
      let document = stage.document
      let ids = Set(
        document.test.images.flatMap { $0.nodes["gate"]?.input ?? [] }.compactMap(\.number))
      let said = try #require(document.test.explanations.first)
      #expect(said.node == "gate" && said.setting == "at")
      #expect(said.text == "\(ids.count) things were followed, none crossed the line.")
      document.test.current = 50
      #expect(!document.test.ways(of: "gate").isEmpty)
      document.choose("gate")
      try await stage.rest(300)
      try stage.picture("why-line")
    }

    // MARK: Using it

    @Test func aGoodFlowHasNothingToExplain() async throws {
      let stage = try await tested(try flow())
      defer { stage.close() }
      let document = stage.document
      let test = document.test
      #expect(test.explanations.isEmpty, "\(test.explanations)")
      #expect(test.problem == nil && test.left == nil)

      // the table says what the engine said
      let image = try #require(test.images.firstIndex { $0.nodes["gate"]?.output.count ?? 0 > 1 })
      test.current = image
      let table = test.table(of: "gate", .output)
      #expect(table.columns.filter(\.isNew).map(\.key).contains("Gate"))
      for row in test.result(of: "gate")!.output {
        for column in table.columns where column.key != "in" {
          let value = row.value(column.key)
          #expect(RowTable.text(row, column.key) == value?.stringValue ?? value?.text ?? "")
        }
      }
      #expect(document.isTaken(document.flow.wires[0]) == true)
      let n = test.result(of: "car")!.output.count
      #expect(document.count(at: WireEnd("car"))?.text == (n == 1 ? "1 box" : "\(n) boxes"))

      // a click on a row marks it in both pictures
      document.choose("gate")
      test.format = .table
      try await stage.rest(300)
      // the first row of Input
      let height = stage.window.contentView!.bounds.height
      try await stage.click(stage.inWindow(CGPoint(x: 120, y: height - 185)))
      #expect(test.chosen?.isSame(test.result(of: "gate")!.input[0]) == true)
      try await stage.rest(500)
      try stage.picture("row-chosen")

      // moving is no change, a setting is
      document.edit("Move") { $0.places["car"] = CGPoint(x: 300, y: 300) }
      #expect(!test.isOld)
      document.edit("Width") { $0.set("name", of: "gate", to: "Door") }
      #expect(test.isOld && document.isTaken(document.flow.wires[0]) == nil)
      document.undo()
      #expect(!test.isOld)
      document.closeTest()
      #expect(!test.isShown && document.canvas.hasBar == false)
    }

    @Test func theButtonAndTheArrows() async throws {
      let stage = try await Stage(try flow())
      defer { stage.close() }
      let test = stage.document.test
      test.part.from = 5
      try await stage.click(stage.inWindow(CGPoint(x: 1352, y: 26)))
      #expect(test.task != nil)
      await test.task?.value
      try await stage.rest(300)
      try #require(test.images.count == 60)
      // next image, in the bar at the bottom
      let bar = stage.window.contentView!.bounds.height - 12 - TestBar.height / 2
      let before = test.current
      try stage.picture("bar")
      try await stage.click(stage.inWindow(CGPoint(x: 439, y: bar)))
      #expect(test.current == before + 1)
      try await stage.click(stage.inWindow(CGPoint(x: 35, y: bar)))
      #expect(test.current == before)
    }

    @Test func theArrowNextToTestOpensTheOptions() async throws {
      let stage = try await Stage(try flow())
      defer { stage.close() }
      let before = Set(NSApplication.shared.windows.map(\.windowNumber))
      try await stage.click(stage.inWindow(CGPoint(x: 1406, y: 26)))
      try await stage.rest(900)
      let new = NSApplication.shared.windows.filter {
        $0.isVisible && !before.contains($0.windowNumber)
      }
      let options = try #require(new.first, "\(NSApplication.shared.windows)")
      try stage.picture("run-options", of: options)
      options.close()
    }

    @Test func onlyTheFirstPartWhenTheRestIsWrong() async throws {
      var wrong = try flow()
      wrong.set("m", of: "car", to: "no-such-model")
      let stage = try await tested(wrong)
      defer { stage.close() }
      let test = stage.document.test
      #expect(test.left?.node == "car")
      #expect(test.has("in") && !test.has("car") && !test.images.isEmpty)
      try await stage.rest(300)
      try stage.picture("first-part")
    }

    // MARK: When something goes wrong

    private func slow() throws -> Flow {
      try Flow(
        text: """
          {"version": 1, "nodes": [
            {"id": "in", "type": "source", "set": {"v": [\(JSONValue.string(video.path()).text)]}},
            {"id": "py", "type": "python", "set": {"code":
              "import time\\ndef run(rows, values):\\n    time.sleep(0.03)\\n    return rows\\n"}}],
           "wires": [["in", "py"]]}
          """)
    }

    private func wait(for test: TestRun, images: Int) async throws {
      for _ in 0..<2000 {
        if case .running(let n) = test.state, n >= images { return }
        try await Task.sleep(for: .milliseconds(10))
      }
      Issue.record("no images")
    }

    @Test func asksBeforeUnknownCode() async throws {
      let stage = try await Stage(try slow())
      defer { stage.close() }
      let document = stage.document
      document.startTest()
      await document.test.task?.value
      #expect(document.codeQuestion?.node.id == "py")
      #expect(document.test.images.isEmpty && !document.test.isRunning && !document.canvas.hasBar)
      document.codeQuestion = nil
      // allowed once: not asked again, also not after typing here
      document.startTest(trusting: true)
      await document.test.task?.value
      #expect(!document.test.images.isEmpty)
      let setting = try #require(
        document.catalog["python"]?.settings.first { $0.key == "code" })
      document.set(
        setting, of: "py", to: "def run(rows, values):\n    return rows\n")
      document.startTest()
      await document.test.task?.value
      #expect(document.codeQuestion == nil && !document.test.images.isEmpty)
      // from somewhere else
      document.edit("Paste") { $0.set("code", of: "py", to: "def run(r, v):\n    return r\n") }
      document.startTest()
      await document.test.task?.value
      #expect(document.codeQuestion?.node.id == "py")
      document.codeQuestion = nil
    }

    @Test func aKilledHostIsSaidAndTheNextTestWorks() async throws {
      let stage = try await Stage(try slow())
      defer { stage.close() }
      let document = stage.document
      document.startTest(trusting: true)
      try await wait(for: document.test, images: 5)
      let engine = try #require(document.engine as? LiveEngine)
      kill(try #require(await engine.processNumber), SIGKILL)
      await document.test.task?.value
      #expect(document.test.problem != nil && !document.test.isRunning)
      #expect(document.test.images.count >= 5)
      try await stage.rest(200)
      try stage.picture("host-killed")
      document.startTest()
      await document.test.task?.value
      #expect(document.test.problem == nil && document.test.images.count > 50)
    }

    @Test func stoppedAndClosed() async throws {
      let stage = try await Stage(try slow())
      defer { stage.close() }
      let document = stage.document
      document.startTest(trusting: true)
      try await wait(for: document.test, images: 5)
      document.stopTest()
      await document.test.task?.value
      #expect(document.test.images.count >= 5 && document.test.images.count < 59)
      document.startTest()
      try await wait(for: document.test, images: 5)
      document.closeTest()
      await document.test.task?.value
      #expect(!document.test.isShown && !document.canvas.hasBar)
    }

    // MARK: Speed

    private func draw(_ stage: Stage) {
      RunLoop.main.run(mode: .default, before: .distantPast)
      stage.window.contentView?.layoutSubtreeIfNeeded()
      CATransaction.flush()
    }

    @Test func theSliderIsSmooth() async throws {
      let stage = try await tested(
        try Flow(
          text: String(
            contentsOf: repo.appending(path: "configs/flow_cars_plates.json"), encoding: .utf8
          )
          .replacing("road.mp4", with: video.path())))
      defer { stage.close() }
      let document = stage.document
      for (id, format) in [
        ("gate", TestRun.Format.image), ("cut", .image), ("gate", .table), ("gate", .json),
      ] {
        document.choose(id)
        document.test.format = format
        try await stage.rest(300)
        var times: [Double] = []
        for i in 0..<120 {
          let start = CACurrentMediaTime()
          document.test.current = i % 60
          draw(stage)
          times.append((CACurrentMediaTime() - start) * 1000)
          try await Task.sleep(for: .milliseconds(4))
        }
        times.sort()
        print(
          "SPEED slider \(id) \(format.rawValue): median \(times[60].plain(1)) ms, 95% below \(times[114].plain(1)) ms, most \(times.last!.plain(1)) ms"
        )
        #expect(times[114] < 50)
      }
    }
  }
}
