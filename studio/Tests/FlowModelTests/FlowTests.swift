import CoreGraphics
import FlowModel
import Foundation
import Testing

private let strange = """
  {"version": 1, "madeBy": "me", "name": "Strange",
   "nodes": [
     {"type": "source", "id": "in", "note": "roof", "set": {"v": ["a.mp4"], "new": 1.50}},
     {"id": "if", "type": "if", "off": false},
     {"id": "out", "type": "show"}],
   "wires": [["in", "if"], ["if:yes", "out"], ["if:no", "out"]],
   "ui": {"in": [40, 120], "zoom": 2}}
  """

@Suite struct FlowTests {
  @Test func keepsWhatItDoesNotKnow() throws {
    var flow = try Flow(text: strange)
    #expect(flow.json == (try JSONValue(parsing: strange)))
    #expect(try Flow(text: flow.text) == flow)
    #expect(flow.text.contains("1.50"))
    flow.set("v", of: "in", to: ["b.mp4"])
    flow.name = "New"
    let object = flow.json.objectValue!
    #expect(object.keys == ["version", "madeBy", "name", "nodes", "wires", "ui"])
    #expect(object["ui"]?.objectValue?["zoom"] == 2)
    #expect(object["nodes"]?.arrayValue?[0].objectValue?["note"] == "roof")
  }

  @Test(arguments: [
    "{}", "[]", #"{"version": 1, "nodes": 1}"#, #"{"version": 1, "nodes": [{"id": "a"}]}"#,
    #"{"version": 1, "wires": [["a"]]}"#,
    #"{"version": 1, "nodes": [{"id": "a", "type": "b"}, {"id": "a", "type": "b"}]}"#,
  ])
  func refuses(text: String) {
    #expect(throws: Flow.Problem.self) { try Flow(text: text) }
  }

  @Test func refusesNewer() {
    #expect(throws: Flow.Problem.newer) { try Flow(text: #"{"version": 2}"#) }
  }

  private func chain() -> Flow {
    Flow(
      nodes: ["a", "b", "c"].map { Node(id: $0, type: $0) },
      wires: [Wire(from: WireEnd("a"), to: "b"), Wire(from: WireEnd("b"), to: "c")])
  }

  @Test func removingHealsTheWires() {
    var flow = chain()
    flow.remove(["b"])
    #expect(flow.wires == [Wire(from: WireEnd("a"), to: "c")])
    flow.remove(["a", "c"])
    #expect(flow.nodes.isEmpty && flow.wires.isEmpty && flow.places.isEmpty)
  }

  @Test func noCircles() {
    var flow = chain()
    for (from, to, works) in [
      ("c", "a", false), ("a", "a", false), ("a", "b", false), ("a", "x", false), ("a", "c", true),
    ] {
      let connected = flow.connect(Wire(from: WireEnd(from), to: to))
      #expect(connected == works, "\(from) to \(to)")
    }
  }

  @Test func addsInTheMiddle() {
    var flow = chain()
    flow.arrange()
    let far = flow.places["c"]!.x
    let id = flow.add("x", on: Wire(from: WireEnd("a"), to: "b"))
    #expect(flow.inOrder == ["a", id, "b", "c"])
    #expect(flow.places["c"]!.x == far + CanvasGrid.column)
    let before = flow.add("x", before: "c")
    #expect(before == "x2" && flow.inOrder == ["a", "x", "b", "x2", "c"])
    let after = flow.add("x", after: WireEnd("b", port: "yes"))
    #expect(flow.wires.last == Wire(from: WireEnd("b", port: "yes"), to: after))
    #expect(Set(flow.places.values.map { "\($0)" }).count == flow.nodes.count)
  }

  @Test func pastesAPart() {
    var flow = chain()
    flow.set("on", of: "c", to: "b")
    flow.arrange()
    let new = flow.paste(flow.part(["b", "c"]))
    #expect(new == ["b2", "c2"])
    #expect(flow.wires.contains(Wire(from: WireEnd("b2"), to: "c2")))
    #expect(flow.wires.count == 3)
    #expect(flow["c2"]?.settings["on"] == "b2")
  }

  @Test func arrangesWithoutCrossingNodes() throws {
    var flow = chain()
    flow.nodes.append(Node(id: "d", type: "d"))
    flow.connect(Wire(from: WireEnd("a"), to: "d"))
    flow.connect(Wire(from: WireEnd("c"), to: "d"))
    flow.arrange()
    #expect(flow.places["a"]!.y == flow.places["c"]!.y)
    #expect(flow.places["d"]!.x > flow.places["c"]!.x)
    #expect(flow.places["d"]!.y > flow.places["c"]!.y)  // not through b and c
  }

  @Test func historyStepsBackAndForth() {
    var flow = chain()
    var history = History()
    let first = flow
    for name in ["A", "AB", "ABC"] {
      history.record(flow, name: "Type", key: "name")
      flow.name = name
    }
    let typed = flow
    history.record(flow, name: "Delete")
    flow.remove(["a"])
    let last = flow
    #expect(history.undoName == "Delete")
    flow = history.undo(flow)!
    #expect(flow == typed)
    flow = history.undo(flow)!
    #expect(flow == first && history.undoName == nil)
    flow = history.redo(flow)!
    flow = history.redo(flow)!
    #expect(flow == last && history.redoName == nil)
  }
}

@Suite struct FileTests {
  private let folder: URL

  init() throws {
    folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
  }

  @Test func unchangedToTheLastByte() throws {
    let url = folder.appending(path: "a.json")
    try strange.write(to: url, atomically: true, encoding: .utf8)
    let file = try FlowFile(reading: url)
    #expect(file.flow.places.count == 3)  // for the canvas, not in the file
    _ = try file.save(file.flow)
    #expect(try String(contentsOf: url, encoding: .utf8) == strange)
  }

  @Test func asksBeforeItOverwrites() throws {
    let url = folder.appending(path: "b.json")
    var flow = Flow(name: "One")
    let file = try FlowFile.create(flow, at: url)
    try strange.write(to: url, atomically: true, encoding: .utf8)
    flow.name = "Two"
    #expect(file.isChangedOutside)
    #expect(throws: FlowFile.SaveProblem.changed) { try file.save(flow) }
    let saved = try file.save(flow, evenIfChanged: true)
    #expect(!saved.isChangedOutside)
    #expect(try FlowFile(reading: url).flow.name == "Two")
  }

  @Test func saveCanFail() {
    #expect(throws: FlowFile.SaveProblem.self) {
      try FlowFile.create(Flow(), at: URL(filePath: "/no/such/a.json"))
    }
  }

  @Test func draftsComeBack() throws {
    let drafts = Drafts(folder: folder.appending(path: "new"))
    #expect(drafts.load().isEmpty)
    let list = [
      Drafts.Draft(file: URL(filePath: "/a b/c.json"), flow: nil),
      Drafts.Draft(file: nil, flow: try Flow(text: strange)),
    ]
    try drafts.save(list)
    #expect(drafts.load() == list)
  }
}
