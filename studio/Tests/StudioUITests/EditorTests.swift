import AppKit
import FlowEngine
import FlowModel
import SwiftUI
import Testing

@testable import StudioUI

extension WindowTests {
  /// The editors with a mouse and a keyboard, in the real window.
  @MainActor @Suite(.serialized) struct EditorTests {
    private func stage(_ nodes: String, _ wires: String, choose id: String) async throws -> Stage {
      var flow = try Flow(text: #"{"version": 1, "nodes": [\#(nodes)], "wires": [\#(wires)]}"#)
      flow.arrange()
      let stage = try await Stage(flow)
      stage.document.choose(id)
      try await stage.rest(500)
      return stage
    }

    private let base =
      #"{"id": "s", "type": "source"}, {"id": "d", "type": "detect", "set": {"look": ["car", "bus"]}}, {"id": "t", "type": "track"}"#

    /// The picture in the settings of a 1440 x 900 window.
    private func onPicture(_ x: CGFloat, _ y: CGFloat, _ stage: Stage) -> CGPoint {
      at(501 + 291 * x, 183 - 164 * y, stage)
    }

    /// From the bottom of the window.
    private func at(_ x: CGFloat, _ up: CGFloat, _ stage: Stage) -> CGPoint {
      let view = stage.window.contentView!
      return CGPoint(x: x, y: view.bounds.height - view.safeAreaInsets.top - up)
    }

    @Test func draggingAnArea() async throws {
      let stage = try await stage(
        base + #", {"id": "z", "type": "zone"}, {"id": "o", "type": "show"}"#,
        #"["s","d"],["d","t"],["t","z"],["z","o"]"#, choose: "z")
      defer { stage.close() }
      let points = {
        Places(stage.document.flow["z"]?.settings["at"] ?? .null)?.points(of: 0) ?? []
      }
      try await stage.drag(onPicture(0.25, 0.25, stage), onPicture(0.1, 0.1, stage))
      #expect(points().count == 4)
      #expect(
        abs((points().first?.x ?? 0) - 0.1) < 0.02 && abs((points().first?.y ?? 0) - 0.1) < 0.02)
      // a small dot becomes a point
      try await stage.drag(onPicture(0.5, 0.75, stage), onPicture(0.5, 0.95, stage))
      #expect(points().count == 5)
      // two clicks: it is gone
      stage.send(.leftMouseDown, onPicture(0.5, 0.95, stage))
      stage.send(.leftMouseUp, onPicture(0.5, 0.95, stage))
      try await Task.sleep(for: .milliseconds(40))
      try await stage.click(onPicture(0.5, 0.95, stage))
      #expect(points().count == 4)
      // the whole area
      try await stage.drag(onPicture(0.5, 0.5, stage), onPicture(0.5, 0.55, stage))
      #expect(abs((points().first?.y ?? 0) - 0.15) < 0.02)
      try stage.picture("edit-area")
      for count in [4, 5, 4] {
        stage.document.undo()
        #expect(points().count == count, "one drag, one step")
      }
      stage.document.undo()
      #expect(stage.document.flow["z"]?.settings["at"] == nil)
    }

    @Test func drawingABox() async throws {
      let stage = try await stage(
        #"{"id": "s", "type": "source"}, {"id": "c", "type": "crop", "set": {"of": "area"}}, {"id": "d", "type": "detect"}, {"id": "o", "type": "show"}"#,
        #"["s","c"],["c","d"],["d","o"]"#, choose: "c")
      defer { stage.close() }
      #expect(stage.document.issues(of: "c").map(\.code) == ["empty"])
      // below the box that says what is wrong
      try await stage.drag(at(560, 50, stage), at(640, 30, stage))
      let points = Places(stage.document.flow["c"]?.settings["at"] ?? .null)?.points(of: 0) ?? []
      #expect(points.count == 2 && points[0].x < points[1].x)
      #expect(stage.document.issues(of: "c").isEmpty)
      try stage.picture("edit-box")
    }

    /// Text fields of the panel, from top to bottom and left to right.
    private func fields(_ stage: Stage) -> [NSTextField] {
      func all(_ view: NSView) -> [NSTextField] {
        (view as? NSTextField).map { [$0] } ?? view.subviews.flatMap(all)
      }
      let frame = { (view: NSView) in view.convert(view.bounds, to: nil) }
      return all(stage.window.contentView!).filter {
        $0.isEditable && frame($0).minX > 480 && frame($0).maxY < 300
      }
      .sorted {
        frame($0).maxY == frame($1).maxY
          ? frame($0).minX < frame($1).minX : frame($0).maxY > frame($1).maxY
      }
    }

    private func write(_ text: String, in field: NSTextField, _ stage: Stage) async throws {
      stage.window.makeFirstResponder(field)
      field.currentEditor()?.selectAll(nil)
      try await stage.type(text)
    }

    @Test func typingATestAndANumber() async throws {
      let stage = try await stage(
        base
          + #", {"id": "o", "type": "show"}, {"id": "f", "type": "filter", "set": {"if": [{"f": "width", "op": ">=", "v": 10}]}}"#,
        #"["s","d"],["d","t"],["t","f"],["f","o"]"#, choose: "f")
      defer { stage.close() }
      try await write("64.5", in: try #require(fields(stage).first), stage)
      #expect(stage.document.flow["f"]?.settings["if"] == [["f": "width", "op": ">=", "v": 64.5]])
      // letters are no number: it stays
      try await write("6x", in: try #require(fields(stage).first), stage)
      #expect(stage.document.flow["f"]?.settings["if"]?.rules?[0].value == 6)
      stage.document.undo()
      #expect(stage.document.flow["f"]?.settings["if"]?.rules?[0].value == 10)
    }

    @Test func typingANameAndTheOthersFollow() async throws {
      let stage = try await stage(
        base
          + #", {"id": "n", "type": "count"}, {"id": "i", "type": "if", "set": {"if": [{"f": "count car", "op": ">=", "v": 2}]}}"#,
        #"["s","d"],["d","t"],["t","n"],["n","i"]"#, choose: "n")
      defer { stage.close() }
      try await write("cars", in: try #require(fields(stage).last), stage)
      #expect(stage.document.flow["n"]?.settings["name"] == "cars")
      #expect(stage.document.renaming?.users == ["i"])
      try stage.picture("edit-name")
      await stage.document.renameUsers()
      #expect(stage.document.flow["i"]?.settings["if"]?.rules?[0].name == "cars car")
    }

    @Test func typingCode() async throws {
      let stage = try await stage(
        base + #", {"id": "p", "type": "python"}"#, #"["s","d"],["d","p"]"#, choose: "p")
      defer { stage.close() }
      func find(_ view: NSView) -> NSTextView? {
        if let text = view as? NSTextView, !text.isFieldEditor { return text }
        return view.subviews.lazy.compactMap(find).first
      }
      let text = try #require(find(stage.window.contentView!))
      stage.window.makeFirstResponder(text)
      text.setSelectedRange(
        NSRange(location: ("def run(rows, values):" as NSString).length, length: 0))
      try await stage.type("\rx = 1")
      #expect(
        stage.document.flow["p"]?.settings["code"]
          == "def run(rows, values):\n    x = 1\n    return rows\n")
      #expect(stage.document.flow.nodes.count == 4, "keys are for the text, not for the canvas")
      stage.document.undo()
      try await stage.rest()
      #expect(text.string == "def run(rows, values):\n    return rows\n")
    }

    @Test func tryingACamera() async throws {
      let stage = try await stage(
        #"{"id": "s", "type": "source", "set": {"from": "rtsp"}}"#, "", choose: "s")
      defer { stage.close() }
      try await write("rtsp://127.0.0.1:1/x", in: try #require(fields(stage).first), stage)
      // not yet: it could be the beginning of a password
      #expect(stage.document.flow["s"]?.settings["url"] == nil)
      await stage.document.finishTyping()?.value
      #expect(stage.document.flow["s"]?.settings["url"] == ["rtsp://127.0.0.1:1/x"])
      let stills = stage.document.stills
      await stills.load(.camera("rtsp://127.0.0.1:1/x"), again: true)
      guard case .failed(let title, _) = stills[.camera("rtsp://127.0.0.1:1/x"), 0] else {
        Issue.record("it should fail")
        return
      }
      #expect(title == stage.document.catalog.issues["camera-offline"]?.title)
    }

    @Test func aConnectionOfItsOwn() async throws {
      let stage = try await stage(
        #"{"id": "s", "type": "source", "set": {"from": "rtsp", "url": ["rtsp://10.0.0.5/a", {"url": "rtsp://me@10.0.0.6/b", "net": "tcp"}]}}"#,
        "", choose: "s")
      defer { stage.close() }
      try stage.picture("camera-connection-closed")
      let cameras = { stage.document.flow["s"]?.settings["url"]?.cameraList ?? [] }
      let before = fields(stage).count
      try await stage.click(stage.inWindow(CGPoint(x: 625, y: 778)))
      try await stage.rest(300)
      #expect(fields(stage).count == before + 2, "how long to wait, when to try again")
      // address, name, password, then these
      let late = try #require(fields(stage).dropFirst(3).first)
      #expect(late.stringValue.isEmpty && late.placeholderString == "200", "as for all cameras")
      try await write("750", in: late, stage)
      #expect(cameras().first == Camera(address: "rtsp://10.0.0.5/a", own: JSONObject([("late", 750)])))
      #expect(cameras().last?.own == JSONObject([("net", "tcp")]), "the other stays as it is")
      await stage.document.settle()
      #expect(!codes(stage.document).contains("bad-setting"))
      late.scrollToVisible(late.bounds.insetBy(dx: 0, dy: -150))
      try await stage.rest()
      try stage.picture("camera-connection-open")
      try await write("\u{7F}", in: late, stage)
      #expect(stage.document.flow["s"]?.settings["url"]?.arrayValue?.first == "rtsp://10.0.0.5/a")
      // a new address keeps the connection
      try await write("10", in: late, stage)
      try await write("rtsp://10.0.0.9/a", in: try #require(fields(stage).first), stage)
      await stage.document.finishTyping()?.value
      #expect(cameras().first == Camera(address: "rtsp://10.0.0.9/a", own: JSONObject([("late", 10)])))
    }

    /// A menu is a loop of its own: choose in it as soon as it is open.
    @Test func choosingInAMenu() async throws {
      let stage = try await stage(
        base + #", {"id": "o", "type": "show"}"#, #"["s","d"],["d","t"],["t","o"]"#, choose: "t")
      defer { stage.close() }
      let how = stage.document.setting("how", of: "t")!
      guard how.options.filter(\.isReady).count > 1 else { return }
      nonisolated(unsafe) var titles: [String] = []
      let token = NotificationCenter.default.addObserver(
        forName: NSMenu.didBeginTrackingNotification, object: nil, queue: nil
      ) { note in
        nonisolated(unsafe) let menu = note.object as! NSMenu
        MainActor.assumeIsolated {
          let items = menu.items.indices.filter { !menu.items[$0].isHidden }
          titles = items.map { menu.items[$0].title }
          if let last = items.last { menu.performActionForItem(at: last) }
          menu.cancelTracking()
        }
      }
      defer { NotificationCenter.default.removeObserver(token) }
      try await stage.click(at(710, 203, stage))
      #expect(titles.count == how.options.count)
      #expect(stage.document.flow["t"]?.settings["how"] != nil)
    }

    @Test func openingTheListOfNames() async throws {
      let stage = try await stage(
        base + #", {"id": "o", "type": "show"}"#, #"["s","d"],["d","t"],["t","o"]"#, choose: "d")
      defer { stage.close() }
      let before = Set(NSApp.windows.map(ObjectIdentifier.init))
      try await stage.click(at(700, 94, stage))
      try await stage.rest(600)
      let list = NSApp.windows.filter { !before.contains(ObjectIdentifier($0)) && $0.isVisible }
      #expect(list.count == 1)
      try list.first.map { try stage.picture("edit-labels", of: $0) }
    }

    @Test func findingANameInAList() async throws {
      var picked: [String] = []
      let list = ChoiceList(
        groups: [ChoiceGroup(title: "", choices: (1...20).map { Choice("name \($0)") })],
        chosen: ["name 3"],
        isMany: true, takesAnything: true
      ) { picked.append($0) }
      let window = KeyWindow(
        contentRect: CGRect(x: 0, y: 0, width: 240, height: 320), styleMask: [.titled],
        backing: .buffered, defer: false)
      window.isReleasedWhenClosed = false
      window.contentView = NSHostingView(rootView: list)
      window.orderFrontRegardless()
      defer { window.close() }
      try await Task.sleep(for: .milliseconds(300))
      func press(_ text: String) async throws {
        for c in text {
          let code: UInt16 = c == "\r" ? 36 : c == "\u{F701}" ? 125 : 0
          window.sendEvent(
            NSEvent.keyEvent(
              with: .keyDown, location: .zero, modifierFlags: [],
              timestamp: ProcessInfo.processInfo.systemUptime,
              windowNumber: window.windowNumber, context: nil, characters: String(c),
              charactersIgnoringModifiers: String(c), isARepeat: false, keyCode: code)!)
          try await Task.sleep(for: .milliseconds(30))
        }
        try await Task.sleep(for: .milliseconds(100))
      }
      try await press("17\r")
      #expect(picked == ["name 17"])
      try await press("new one\r")
      #expect(picked == ["name 17", "new one"])
      try await press("\u{F701}\u{F701}\r")
      #expect(picked == ["name 17", "new one", "name 2"])
    }
  }
}

private final class KeyWindow: NSWindow {
  override var isKeyWindow: Bool { true }
}
