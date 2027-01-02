import AppKit
import FlowEngine
import FlowModel
import Foundation
import Testing

@testable import StudioUI

private let samples = repo.appending(path: "samples")
private func sample(_ name: String) -> URL { samples.appending(path: name) }

extension WindowTests {
  /// From an empty window to a flow that runs.
  @MainActor @Suite(.serialized, .timeLimit(.minutes(4))) struct StartTests {
    nonisolated private static let videos: [(id: String, video: String, file: String?)] = [
      ("1-count-cars", "deepstream/sample_720p.mp4", "cars.csv"),
      ("2-cars-and-plates", "deepstream/sample_720p.mp4", nil),
      ("3-people-in-an-area", "deepstream/sample_walk.mov", "people.csv"),
      ("4-read-text", "ocr_demo.mp4", "text.csv"),
      ("5-send-an-alert", "deepstream/sample_walk.mov", nil),
    ].filter { FileManager.default.fileExists(atPath: sample($0.1).path()) }

    private func until(_ what: String, _ seconds: Double = 60, _ isTrue: () -> Bool) async throws {
      for _ in 0..<Int(seconds * 50) {
        if isTrue() { return }
        try await Task.sleep(for: .milliseconds(20))
      }
      Issue.record("never: \(what)")
    }

    /// The mouse goes from Home to a flow and back.
    @Test func home() async throws {
      let stage = try await Stage(atHome: true)
      defer { stage.close() }
      #expect(stage.workspace.examples.count == 5)
      try await stage.rest(300)
      try stage.screenshot("home-new")
      // "Blank flow", the first card at the left
      try await stage.click(CGPoint(x: 400, y: 120))
      #expect(stage.document.flow.nodes.map(\.type) == ["source"])
      try await stage.rest(400)
      try stage.screenshot("home-blank")

      let folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
      try Folders.make(folder.path(percentEncoded: false))
      for (i, name) in ["Gate 2 cars", "Shop door", "Parking"].enumerated() {
        stage.workspace.start(stage.workspace.examples[i])
        #expect(
          stage.workspace.save(stage.document, as: folder.appending(path: "\(name).json")))
        if i > 0 { stage.workspace.close(stage.document) }
      }
      stage.workspace.take([URL(filePath: "/tmp/a.mp4")])
      stage.workspace.goHome()
      await stage.workspace.shelf.settle()
      try await stage.rest(400)
      #expect(stage.workspace.ownFlows.count == 3)
      try stage.screenshot("home-own")
      // the first of "Your flows"
      try await stage.click(CGPoint(x: 400, y: 290))
      #expect(stage.workspace.current != nil)
    }

    @Test func fitsInASmallWindow() async throws {
      let stage = try await Stage(atHome: true, size: CGSize(width: 900, height: 600))
      defer { stage.close() }
      try await stage.rest(300)
      try stage.screenshot("home-small")
      stage.workspace.start(stage.workspace.examples[4])
      try await stage.rest(400)
      try stage.picture("steps-small")
    }

    @Test func droppedVideoIsInTheSource() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      let video = URL.temporaryDirectory.appending(path: "no such.mp4")
      #expect(!stage.workspace.take([URL(filePath: "/tmp/a.xyz")]))
      #expect(stage.workspace.take([video]))
      let document = stage.document
      try await stage.rest(300)
      #expect(document.flow.nodes.map(\.type) == ["source"])
      #expect(document.selected?.id == "source" && document.isPanelOpen)
      #expect(document.videos(of: document.flow.nodes[0]).count == 1)
      try stage.picture("start-video")

      // one more goes into the same list
      #expect(stage.workspace.take([video.deletingLastPathComponent().appending(path: "b.mov")]))
      #expect(document.videos(of: document.flow.nodes[0]).map(\.name) == ["no such.mp4", "b.mov"])
      document.undo()
      document.undo()
      #expect(document.isUntouched)

      // what comes next is one click away
      stage.workspace.take([video])
      document.isPanelOpen = false
      try await stage.rest(300)
      try stage.picture("start-hint")
      let dot = stage.output("source")
      try await stage.click(CGPoint(x: dot.x + 80, y: dot.y))
      #expect(stage.canvas.picker?.target == .after(WireEnd("source")))
      try stage.picture("start-next")
    }

    @Test func camera() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      stage.document.addCamera()
      try await stage.rest(300)
      let node = try #require(stage.document.flow.nodes.first)
      #expect(node.settings["from"] == "rtsp" && stage.document.shownSetting == "url")
      try stage.picture("start-camera")
      // a video instead: back to files
      stage.document.addVideos([URL(filePath: "/tmp/a.mp4")])
      #expect(stage.document.flow.nodes.count == 1)
      #expect(stage.document.flow.nodes[0].settings["from"] == nil)
    }

    /// All five, without touching a file: open, choose a video, test, run.
    @Test(arguments: videos.indices) func example(_ i: Int) async throws {
      let (id, video, file) = Self.videos[i]
      let stage = try await Stage(atHome: true)
      defer { stage.close() }
      let example = try #require(stage.workspace.examples.first { $0.id == id })
      stage.workspace.start(example)
      #expect(stage.workspace.documents.count == 1)
      let document = stage.document
      try await stage.rest(400)
      #expect(document.title == example.title && document.isUntouched)
      #expect(document.nextStep?.id == 0 && document.selected?.type == "source")
      try stage.picture("\(id)-opened")

      let folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
      try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
      let place = folder.appending(path: "flow.json")
      #expect(stage.workspace.save(document, as: place))
      stage.workspace.take([sample(video)])
      try await stage.rest()
      #expect(document.report.issues.isEmpty, "\(document.report.issues)")

      // the steps in the middle: look at the setting, which is fine as it is
      while let step = document.nextStep, step.task != .test {
        #expect(step.id > 0)
        document.go(to: step)
        try await stage.rest(500)
        try stage.picture("\(id)-step-\(step.id + 1)")
        document.isPanelOpen = false
        #expect(document.nextStep?.id == step.id + 1)
      }
      if id.hasPrefix("3") || id.hasPrefix("5") { document.test.part.from = 4 }
      document.go(to: try #require(document.nextStep))
      await document.test.task?.value
      try await stage.rest(300)
      #expect(document.test.images.count > 20 && document.test.issues.isEmpty)
      #expect(document.nextStep?.task == .run)
      try stage.picture("\(id)-tested")

      document.go(to: try #require(document.nextStep))
      #expect(document.isPreview)
      try await until("images") { document.play.stats.images.first ?? 0 > 60 }
      if file != nil {
        try await until("saved") { document.play.done["save"]?.count ?? 0 > 0 }
      }
      try stage.picture("\(id)-runs")
      #expect(document.nextStep == nil)
      document.stopPlay()
      try await until("stopped") { !document.play.isRunning }
      if let file {
        #expect(FileManager.default.fileExists(atPath: folder.appending(path: file).path()))
      }

      document.isPreview = false
      try await stage.rest(300)
      try stage.picture("\(id)-done")
      document.hideSteps()
      #expect(document.steps.isEmpty)
      document.undo()
      #expect(!document.steps.isEmpty)
    }

    @Test func guideForAMissingModel() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      stage.workspace.start(stage.workspace.examples[0])
      let document = stage.document
      try await stage.rest()
      let fix = Fix.guide(
        "models", run: "'/Applications/MLStream Studio.app/Contents/Resources/tools/export_deim.sh'"
      )
      let issue = Issue(
        code: "model-missing", text: "deim-n.mlpackage is not there", node: "cars", setting: "m",
        fix: fix)
      #expect(document.label(of: fix, for: issue) == "Show me how")
      #expect(document.label(of: .guide("new", run: nil), for: issue) == nil)
      document.apply(fix, of: issue)
      try await stage.rest(600)
      #expect(document.guide?.guide.steps.count == 3)
      let sheet = try #require(stage.window.attachedSheet)
      try stage.picture("guide", of: sheet)
      document.guide = nil
      try await stage.rest(600)
      #expect(stage.window.attachedSheet == nil)

      // as long as it is not solved, it looks again and again
      let empty = try #require(document.issues.first { $0.code == "empty" })
      document.apply(
        fix, of: Issue(code: "empty", text: "", node: empty.node, setting: "v", fix: fix))
      try await stage.rest(600)
      #expect(!document.isSolved(empty))
      try stage.picture("guide-open", of: try #require(stage.window.attachedSheet))
      document.addVideos([URL(filePath: "/tmp/a.mp4")])
      try await until("solved", 10) { document.isSolved(empty) }
      document.guide = nil
      try await stage.rest(600)
    }
  }
}
