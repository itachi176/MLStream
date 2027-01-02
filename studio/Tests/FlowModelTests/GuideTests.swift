import FlowModel
import Foundation
import Testing

private let sample = """
  {"version": 1, "name": "Sample", "nodes": [{"id": "in", "type": "source"}], "wires": [],
   "ui": {"guide": {"say": "For a test", "steps": [
     {"say": "Choose", "node": "in", "setting": "v"}, {"say": "Dance", "do": "dance"},
     {"say": "Try", "do": "test"}, {"say": "Go", "do": "run"}]}, "in": [0, 0]}}
  """

@Suite struct GuideTests {
  @Test func readsAndKeepsIt() throws {
    let flow = try Flow(text: sample)
    #expect(flow.guide?.say == "For a test")
    #expect(
      flow.guide?.steps.map(\.task) == [.set(node: "in", setting: "v", was: nil), .test, .run])
    #expect(flow.json == (try JSONValue(parsing: sample)))
    #expect(Example(id: "1", flow: flow).title == "Sample")
  }

  @Test func canBeDropped() throws {
    var flow = try Flow(text: sample)
    flow.dropGuide()
    #expect(flow.json.objectValue?["ui"]?.objectValue?.keys == ["in"])
    #expect(try Flow(text: flow.text).guide == nil)
  }

  @Test func filesThatAreNoFlowsAreLeftOut() throws {
    let folder = URL.temporaryDirectory.appending(path: "examples-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try Data(sample.utf8).write(to: folder.appending(path: "2-b.json"))
    try Data(sample.utf8).write(to: folder.appending(path: "1-a.json"))
    try Data("{".utf8).write(to: folder.appending(path: "0.json"))
    try Data(sample.utf8).write(to: folder.appending(path: "note.txt"))
    #expect(Example.all(in: folder).map(\.id) == ["1-a", "2-b"])
    #expect(Example.all(in: nil).isEmpty)
  }
}
