import FlowEngine
import FlowModel
import Foundation
import Testing

@testable import StudioUI

/// Every setting that the engine has can be set, and what the editors write
/// is what the engine takes.
@MainActor @Suite(.serialized) struct SettingsTests {
  private let engine = LiveEngine()

  /// Two that are not the default, as far as there are two.
  private func samples(_ setting: Setting) throws -> [JSONValue] {
    switch setting.kind {
    case .pick(let options):
      return options.filter { $0.isReady && .string($0.value) != setting.standard }
        .map { .string($0.value) }
    case .number(let min, let max, _, _): return [.number(min), .number(max)]
    case .on: return [.bool(setting.standard != true)]
    case .text, .json: break
    }
    switch setting.editor {
    case "files": return [["a.mp4", "b.mp4"]]
    case "cameras":
      return [
        ["rtsp://10.0.0.5/one", "rtsp://10.0.0.6/two"],
        [
          "rtsp://10.0.0.5/one",
          ["url": "rtsp://10.0.0.6/two", "net": "tcp", "late": 500, "again": 10],
        ],
      ]
    case "model":
      return setting.options.filter { $0.isReady && .string($0.value) != setting.standard }
        .map { .string($0.value) }
        + setting.kinds.map { ["file": "x.mlpackage", "kind": .string($0.value)] }
        + (setting.kinds.isEmpty ? [["file": "x.mlpackage"]] : [])
    case "labels": return [["car", "bus"]]
    case "line": return [["*": [[0, 0], [1, 1]]], ["0": [[0.5, 0], [0.5, 1]]]]
    case "box": return [["*": [[0.1, 0.1], [0.4, 0.5]]]]
    case "area": return [["*": [[0, 0], [1, 0], [1, 1]]]]
    case "rules": return [["f": "things", "op": ">=", "v": 2]].map { [$0] }
    case "value":
      return ["name"].filter { $0 != setting.standard }
        + ["all"].filter { _ in !setting.options.isEmpty && setting.options[0].value == "all" }
    case "node": return ["detect"]
    case "name": return ["My name"]
    case "save": return ["out.csv"]
    case "code": return ["def run(rows, values):\n    return []\n"]
    case "outputs":
      return [
        [["name": "speed", "type": "number"], ["name": "say", "type": "text", "of": "image"]]
      ]
    case nil: return ["http://10.0.0.7/hook"]
    default:
      throw CocoaError(
        .featureUnsupported,
        userInfo: [NSLocalizedDescriptionKey: "no editor for \(setting.editor ?? "")"])
    }
  }

  @Test func allOfThem() async throws {
    let catalog = try await engine.catalog()
    var count = 0
    for type in catalog.nodes where type.isReady {
      for setting in type.settings {
        count += 1
        for value in try samples(setting) {
          // behind a Detect with a Track, so that there is something to choose
          var flow = try Flow(
            text: """
              {"version": 1, "nodes": [{"id": "source", "type": "source"},
                {"id": "detect", "type": "detect"}, {"id": "track", "type": "track"}],
               "wires": [["source", "detect"], ["detect", "track"]]}
              """)
          let id =
            flow.nodes.first { $0.type == type.type }?.id
            ?? flow.add(type.type, after: WireEnd("track"))
          let document = FlowDocument(flow: flow, catalog: catalog, engine: engine)
          let before = document.flow
          // what it depends on
          for other in type.settings where setting.dependsOn(other) {
            for option in other.options where !type.uses(setting, in: document.flow[id]!) {
              document.set(other, of: id, to: .string(option.value))
            }
          }
          #expect(type.uses(setting, in: document.flow[id]!))
          document.set(setting, of: id, to: value)
          #expect(
            document.flow[id]!.settings[setting.key] == (value == setting.standard ? nil : value),
            "\(type.type).\(setting.key)")
          await document.settle()
          let bad = document.issues(of: id).filter {
            $0.setting == setting.key
              && ["bad-setting", "not-yet", "no-value", "empty"].contains($0.code)
          }
          // a row has no "things": only If can test them
          if !(type.type == "filter" && setting.key == "if") {
            #expect(bad.isEmpty, "\(type.type).\(setting.key) = \(value.text): \(bad.map(\.text))")
          }
          while document.history.undoName != nil { document.undo() }
          #expect(document.flow == before)
        }
      }
    }
    #expect(count == 71)
  }

  // MARK: Tests on values

  private func document(_ nodes: String, _ wires: String) async throws -> FlowDocument {
    let flow = try Flow(text: #"{"version": 1, "nodes": [\#(nodes)], "wires": [\#(wires)]}"#)
    let document = FlowDocument(flow: flow, catalog: try await engine.catalog(), engine: engine)
    await document.settle()
    return document
  }

  @Test func rulesOfferWhatIsThere() async throws {
    let document = try await document(
      """
      {"id": "s", "type": "source"}, {"id": "cars", "type": "detect", "set": {"look": ["car", "bus"]}},
      {"id": "t", "type": "track"}, {"id": "z", "type": "zone"}, {"id": "n", "type": "count"},
      {"id": "p", "type": "detect", "set": {"m": "plate"}}, {"id": "f", "type": "filter"},
      {"id": "i", "type": "if"}
      """,
      #"["s","cars"],["cars","t"],["t","z"],["z","n"],["n","p"],["p","f"],["f","i"]"#)
    let names = RuleNames(document: document, node: "f")
    #expect(names.groups.first?.choices.map(\.label).contains("width") == true)
    #expect(names.groups.last?.title == "Of the thing around it")

    var rule = names.first
    #expect(rule.name == "name" && rule.sign == "=" && rule.value == "car")
    #expect(names.words(rule).map(\.id).prefix(2) == ["car", "bus"])
    rule = names.rule(rule, with: RuleNames.id("width", true))
    #expect(rule.isOfParent && rule.name == "width" && rule.sign == ">=" && rule.value == 1)
    rule.value = 60
    #expect(names.rule(rule, with: "height").value == 60, "the number stays")
    rule = names.rule(rule, with: "Area 1")
    #expect(!rule.isOfParent && rule.sign == "=" && rule.value == "inside")
    #expect(names.words(rule).map(\.id) == ["inside", "outside"])

    // each of them is fine for the engine
    for node in ["f", "i"] {
      let names = RuleNames(document: document, node: node)
      let setting = document.setting("if", of: node)!
      #expect(!names.groups.isEmpty)
      for choice in names.groups.flatMap(\.choices) {
        let rule = names.rule(names.first, with: choice.id)
        document.set(setting, of: node, to: JSONValue([rule]))
        await document.settle()
        #expect(names.knows(rule))
        #expect(
          document.issues(of: node).filter { $0.setting == "if" }.isEmpty, "\(node): \(choice)")
      }
    }
    // the groups of Count, by name
    let image = RuleNames(document: document, node: "i").groups.flatMap(\.choices).map(\.label)
    #expect(image.contains("count car") && image.contains("in Area 1") && image.contains("things"))
  }

  // MARK: Names

  @Test func othersFollowANewName() async throws {
    let document = try await document(
      """
      {"id": "s", "type": "source"}, {"id": "d", "type": "detect"}, {"id": "t", "type": "track"},
      {"id": "l", "type": "line"}, {"id": "n", "type": "count", "set": {"by": "Door crossed"}},
      {"id": "i", "type": "if", "set": {"if": [{"f": "Door in", "op": ">=", "v": 3}, {"f": "count in", "op": "<=", "v": 9}]}},
      {"id": "x", "type": "if", "set": {"if": [{"f": "things", "op": ">=", "v": 1}]}}
      """,
      #"["s","d"],["d","t"],["t","l"],["l","n"],["n","i"],["i:yes","x"]"#)
    let before = document.flow
    let name = document.setting("name", of: "l")!
    for text in ["Doo", "G", "Gate"] {
      document.rename(name, of: "l", to: text)
      await document.settle()
    }
    #expect(document.renaming?.users == ["n", "i"])
    await document.renameUsers()
    #expect(document.renaming == nil)
    #expect(document.flow["n"]?.settings["by"] == "Gate crossed")
    #expect(document.flow["i"]?.settings["if"]?.rules?.map(\.name) == ["Gate in", "count in"])
    await document.settle()
    #expect(
      document.report.issues.filter { ["n", "i", "x"].contains($0.node) && !$0.isWarning }.isEmpty)
    document.undo()
    #expect(document.flow == before, "one step")

    // "count in" is a group of the other one
    document.rename(document.setting("name", of: "n")!, of: "n", to: "cars")
    #expect(document.renaming?.users == ["i"])
    await document.renameUsers()
    #expect(document.flow["i"]?.settings["if"]?.rules?.map(\.name) == ["Door in", "cars in"])

    // nobody uses it: nothing to offer
    document.undo()
    document.rename(document.setting("name", of: "l")!, of: "l", to: "Door")
    #expect(document.renaming == nil)
  }

  // MARK: Models, places, code

  @Test func aModelOfTheUser() async throws {
    let document = try await document(#"{"id": "d", "type": "detect"}"#, "")
    let setting = document.setting("m", of: "d")!
    #expect(setting.options.allSatisfy { !$0.isReady || $0.note?.contains("License") == true })
    document.useModel(document.folder.appending(path: "my/cars.mlpackage"), setting, of: "d")
    #expect(document.flow["d"]?.settings["m"] == ["file": "my/cars.mlpackage", "kind": "yolo"])
    document.undo()
    #expect(document.flow["d"]?.settings["m"] == nil)
  }

  @Test func shapesUnderTheMouse() {
    let size = CGSize(width: 200, height: 100)
    var area = PlaceShape(kind: .area, points: PlaceShape.start(.area), count: 3...5)
    #expect(area.grip(at: CGPoint(x: 52, y: 27), in: size) == .point(0))
    #expect(area.grip(at: CGPoint(x: 100, y: 26), in: size) == .middle(0))
    #expect(area.grip(at: CGPoint(x: 90, y: 50), in: size) == .all)
    #expect(area.grip(at: CGPoint(x: 10, y: 90), in: size) == nil)
    area = area.moved(.middle(0), by: CGSize(width: 0, height: -0.2))
    #expect(area.points.count == 5 && abs(area.points[1].y - 0.05) < 1e-9)
    #expect(area.middles.isEmpty, "no more points than the engine takes")
    area = area.removing(1).removing(0)
    #expect(area.points.count == 3 && !area.canRemove && area.removing(0) == area)
    // never out of the picture
    let moved = area.moved(.all, by: CGSize(width: 5, height: -5))
    #expect(moved.points.allSatisfy { (0...1).contains($0.x) && (0...1).contains($0.y) })
    #expect(
      abs(moved.points[0].x - moved.points[1].x - (area.points[0].x - area.points[1].x)) < 1e-9)

    let box = PlaceShape(kind: .box, points: PlaceShape.start(.box), count: 2...2)
    let wider = box.moved(.point(1), by: CGSize(width: 0.1, height: -0.1))
    #expect(wider.points == [CGPoint(x: 0.25, y: 0.15), CGPoint(x: 0.85, y: 0.75)])
    #expect(
      box.drawn(from: CGPoint(x: 0.9, y: 0.2), to: CGPoint(x: 0.5, y: 2)).points == [
        CGPoint(x: 0.5, y: 0.2), CGPoint(x: 0.9, y: 1),
      ])
  }

  @Test func linesOfCode() {
    #expect(CodeField.line(in: "line 12: NameError: name 'y'") == 12)
    #expect(CodeField.line(in: "image skipped: line 2: x") == 2)
    #expect(CodeField.line(in: "no number") == nil)
    let code = "def run(rows, values):\n    for r in rows:"
    #expect(CodeField.Coordinator.indent(of: code, at: 22) == "    ")
    #expect(CodeField.Coordinator.indent(of: code, at: (code as NSString).length) == "        ")
    #expect(CodeField.Coordinator.indent(of: "a = 1", at: 5) == "")
  }

  @Test func videosAreNumbered() async throws {
    let document = try await document(
      #"{"id": "s", "type": "source", "set": {"v": ["a/one.mp4", "two.mp4"]}}, {"id": "d", "type": "detect"}"#,
      #"["s","d"]"#)
    let videos = document.videos(before: "d")
    #expect(videos.map(\.name) == ["one.mp4", "two.mp4"] && videos.map(\.id) == [0, 1])
    #expect(videos[0].video == .file(document.folder.appending(path: "a/one.mp4")))
    document.edit("x") {
      $0.set("from", of: "s", to: "rtsp")
      $0.set("url", of: "s", to: "rtsp://me:secret@10.0.0.5/x")
    }
    #expect(document.videos(before: "d").map(\.name) == ["10.0.0.5"])
    #expect(document.videos(before: "s").isEmpty)
    // one with a connection of its own keeps its number
    document.edit("x") {
      $0.set("url", of: "s", to: [["url": "rtsp://10.0.0.6/a", "net": "tcp"], "rtsp://10.0.0.7/b"])
    }
    #expect(document.videos(before: "d").map(\.name) == ["10.0.0.6", "10.0.0.7"])
    #expect(document.videos(before: "d").first?.video == .camera("rtsp://10.0.0.6/a"))
    let type = try #require(document.catalog["source"])
    #expect(type.summary(of: try #require(document.flow["s"])) == "10.0.0.6, 10.0.0.7")
    #expect(
      type.companions(of: try #require(document.setting("url", of: "s"))).map(\.key)
        == ["net", "late", "again"])
  }
}
