import AppKit
import FlowEngine
import FlowModel
import Foundation
import Testing

@testable import StudioUI

private let video = repo.appending(path: "samples/deepstream/sample_720p.mp4")
private let hasVideo = FileManager.default.fileExists(atPath: video.path())

extension WindowTests {
  /// Flows that run in Preview, with the real engine.
  @MainActor @Suite(.serialized, .enabled(if: hasVideo), .timeLimit(.minutes(3)))
  struct PreviewTests {
    private let folder = URL.temporaryDirectory.appending(path: "studio-play-\(UUID().uuidString)")

    private func flow(_ source: String? = nil, show: Bool = true) throws -> Flow {
      let source = source ?? #"{"v": [\#(JSONValue.string(video.path()).text)]}"#
      let file = JSONValue.string(folder.appending(path: "a.csv").path()).text
      try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
      var flow = try Flow(
        text: """
          {"version": 1, "nodes": [
            {"id": "in", "type": "source", "set": \(source)},
            {"id": "car", "type": "detect", "set": {"m": "deim", "look": ["car"]}},
            {"id": "save", "type": "save", "set": {"file": \(file), "when": "all"}}\(show ? #", {"id": "show", "type": "show"}"# : "")],
           "wires": [["in", "car"], ["car", "save"]\(show ? #", ["car", "show"]"# : "")]}
          """)
      flow.arrange()
      return flow
    }

    private func until(
      _ what: String, _ seconds: Double = 30, _ isTrue: () -> Bool
    ) async throws {
      for _ in 0..<Int(seconds * 50) {
        if isTrue() { return }
        try await Task.sleep(for: .milliseconds(20))
      }
      Issue.record("never: \(what)")
    }

    private func finish(_ stage: Stage) async throws {
      stage.document.stopPlay()
      try await until("stopped") { !stage.document.play.isRunning }
      stage.close()
    }

    @Test func runsShowsAndStops() async throws {
      let stage = try await Stage(try flow())
      let document = stage.document
      document.isPreview = true
      try await stage.rest(300)
      try stage.picture("preview-start")
      document.startPlay()
      try await stage.rest(100)
      try stage.picture("preview-starting")
      try await until("stats") { document.play.stats.images.first ?? 0 > 60 }
      try await until("saved") { document.play.done["save"]?.count ?? 0 > 20 }
      #expect(document.play.screen.count > 30)
      #expect(document.play.time.map { $0.used > 1 && ($0.room ?? 0) > 20 } == true)
      #expect(document.play.stats.times["car"] ?? 0 > 1)
      try await stage.rest(300)
      try stage.picture("preview-running")
      // it goes on in Build
      document.isPreview = false
      try await stage.rest(300)
      try stage.picture("preview-in-build")
      let before = document.play.stats.images[0]
      try await until("more") { document.play.stats.images[0] > before + 20 }
      document.isPreview = true
      document.stopPlay()
      try await until("stopped") { document.play.ended == .stopped }
      try await stage.rest(300)
      try stage.picture("preview-stopped")
      let text = try String(contentsOf: folder.appending(path: "a.csv"), encoding: .utf8)
      #expect(text.split(separator: "\n").count == (document.play.done["save"]?.count ?? 0) + 1)
      stage.close()
    }

    @Test func settingsAreUsedAtOnceOrAfterARestart() async throws {
      let stage = try await Stage(try flow())
      let document = stage.document
      document.startPlay()
      try await until("running") { document.play.state == .running }
      let setting = { (key: String, node: String) in
        document.catalog[document.flow[node]!.type]!.settings.first { $0.key == key }!
      }
      // as a slider does it
      for i in 1...30 { document.set(setting("thick", "show"), of: "show", to: .number(Double(i))) }
      try await until("told") { document.play.told?.worksLike(document.flow) == true }
      #expect(!document.play.needsRestart)
      // one that the engine does not take: it goes on as it was
      document.edit("x") { $0.set("thick", of: "show", to: 7000) }
      await document.settle()
      await document.play.telling?.value
      #expect(document.isWrong && document.play.told?["show"]?.settings["thick"] == .number(30))
      #expect(!document.play.needsRestart)
      document.undo()
      await document.settle()
      await document.play.telling?.value
      #expect(document.play.told?.worksLike(document.flow) == true)
      // another model
      document.choose("car")
      document.set(setting("m", "car"), of: "car", to: "yolo")
      try await until("restart") { document.play.needsRestart }
      try await stage.rest(300)
      try stage.picture("preview-settings")
      // back again: nothing to restart
      document.undo()
      try await until("no restart") { !document.play.needsRestart }
      // another shape
      document.setOn(false, ["save"])
      try await until("restart for a node") { document.play.needsRestart }
      document.restartPlay()
      try await until("running again") {
        document.play.state == .running && document.play.told?["save"]?.isOff == true
      }
      #expect(!document.play.needsRestart)
      try await finish(stage)
    }

    @Test func twoFlowsAndAClosedOne() async throws {
      let stage = try await Stage(try flow())
      let first = stage.document
      first.startPlay()
      try await until("running") { first.play.screen.count > 5 }
      stage.workspace.new()
      let second = stage.document
      second.edit("Test") { $0 = try! self.flow(show: false) }
      second.startPlay()
      try await until("fast") { second.play.stats.images.first ?? 0 > 60 }
      try await stage.rest(300)
      try stage.picture("preview-no-show")
      second.addShow()
      #expect(second.screenNode != nil)
      #expect(
        second.flow.wires.contains { $0.from.node == "car" && $0.to == second.screenNode?.id })
      try await until("restart") { second.play.needsRestart }
      let count = first.play.screen.count
      try await until("the first goes on") { first.play.screen.count > count + 20 }
      // closing a flow ends it
      stage.workspace.remove(second)
      try await until("closed") { !second.play.isRunning }
      stage.workspace.current = first
      try await finish(stage)
    }

    @Test func asksBeforeUnknownCodeAndNeverSendsIt() async throws {
      var flow = try flow()
      let code = "def run(rows, values):\n    return rows\n\n"
      let id = flow.add("python", on: Wire(from: WireEnd("in"), to: "car"))
      flow.set("code", of: id, to: .string(code))
      let stage = try await Stage(flow)
      let document = stage.document
      document.startPlay()
      try await until("asked") { document.codeQuestion != nil }
      #expect(!document.play.isRunning)
      let ask = document.codeQuestion
      document.codeQuestion = nil
      ask?.run()
      try await until("running") { document.play.state == .running }
      // not typed here
      document.edit("Paste") { $0.set("code", of: id, to: .string(code + "# x")) }
      try await until("waits") { document.play.needsRestart }
      #expect(document.play.told?[id]?.settings["code"] == .string(code))
      try await finish(stage)
    }

    /// Wrong password, then the right one in its field: nothing of it is in the
    /// flow, the draft or what is shown.
    @Test func aCameraWithAPassword() async throws {
      let secret = "S3cr/t@x"
      let server = Process()
      server.executableURL = repo.appending(path: "build/tools/rtsp-test-server")
      server.arguments = ["--port", "8599", "--login", "me:\(secret)", "test", "test"]
      (server.standardOutput, server.standardError) = (FileHandle.nullDevice, FileHandle.nullDevice)
      try server.run()
      defer { server.terminate() }
      try await Task.sleep(for: .seconds(1.5))
      let stage = try await Stage(
        try flow(
          #"{"from": "rtsp", "url": ["rtsp://me@127.0.0.1:8599/cam0", "rtsp://me@127.0.0.1:8599/cam1"]}"#
        ))
      let document = stage.document
      document.startPlay()
      try await until("asks for it") {
        document.play.problems.contains { $0.issue.code == "camera-password" }
      }
      try await stage.rest(300)
      try stage.picture("preview-password")
      let issue = try #require(document.play.problems.first?.issue)
      #expect(document.label(of: issue.fix!, for: issue) == "Enter password")
      document.apply(issue.fix!, of: issue)
      try await stage.rest(400)
      try stage.picture("preview-password-field")
      try await stage.type(secret + "\r")
      try await until("kept") { document.passwords.has(CameraLogin(user: "me", host: "127.0.0.1")) }
      #expect(document.play.needsRestart)
      document.restartPlay()
      try await until("pictures") {
        document.play.stats.images.allSatisfy { $0 > 20 } && document.play.stats.images.count == 2
      }
      #expect(document.play.problems.isEmpty)
      #expect(document.play.stats.delay ?? 9 < 2)
      try await stage.rest(300)
      try stage.picture("preview-camera")
      for text in [document.flow.text, document.issues.map(\.text).joined(), "\(document.history)"]
      {
        #expect(!text.contains("S3cr"))
      }
      try await finish(stage)
    }

    /// Pasted with everything in it: split when the field is left.
    @Test func aPastedAddressLosesItsPassword() async throws {
      let stage = try await Stage(try flow(#"{"from": "rtsp", "url": ["rtsp://10.0.0.5/a"]}"#))
      defer { stage.close() }
      let document = stage.document
      document.choose("in")
      try await stage.rest(300)
      let field = try #require(stage.field("rtsp://10.0.0.5/a"))
      stage.window.makeFirstResponder(field)
      field.currentEditor()?.selectAll(nil)
      field.currentEditor()?.insertText("rtsp://you:p@ss/1@10.0.0.6:554/b")
      try await stage.rest()
      #expect(!document.flow.text.contains("p@ss"))
      try stage.picture("camera-typing")
      try await stage.type("\r")
      let login = CameraLogin(user: "you", host: "10.0.0.6")
      try await until("kept") { document.passwords.has(login) }
      #expect(document.flow.json.cameras.map(\.text) == ["rtsp://you@10.0.0.6:554/b"])
      #expect(try document.engine.passwords.password(for: login) == "p@ss/1")
      #expect(!document.flow.text.contains("ss/1") && !"\(document.history)".contains("ss/1"))
      try await stage.rest(300)
      try stage.picture("camera-split")
      // a keychain that says no
      document.problem = AppIssue(.keychainRefused, "The user name or passphrase is not correct.")
      try await stage.rest(300)
      document.problem = nil
    }
  }
}

extension Stage {
  /// The text field with this text.
  func field(_ text: String) -> NSTextField? {
    func find(_ view: NSView) -> NSTextField? {
      if let field = view as? NSTextField, field.isEditable, field.stringValue == text {
        return field
      }
      return view.subviews.lazy.compactMap(find).first
    }
    return find(window.contentView!)
  }
}
