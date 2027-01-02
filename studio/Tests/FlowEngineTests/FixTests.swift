import FlowEngine
import FlowModel
import Foundation
import Testing

private func flow(_ nodes: String, _ wires: String) throws -> Flow {
  var flow = try Flow(text: "{\"version\": 1, \"nodes\": [\(nodes)], \"wires\": [\(wires)]}"
    .replacing("'", with: "\""))
  flow.placeNewNodes()
  return flow
}

private let source = "{'id': 'in', 'type': 'source', 'set': {'v': ['clip.mp4']}}"
private let detect = "{'id': 'd', 'type': 'detect'}"
private let show = "{'id': 'out', 'type': 'show'}"

/// Every repair that changes the flow: one click, and the issue is gone.
@Suite struct FixTests {
  let engine = LiveEngine()
  let folder: URL

  init() throws {
    folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try Data().write(to: folder.appending(path: "clip.mp4"))
  }

  static let broken: [(code: String, nodes: String, wires: String)] = [
    ("no-source", "\(detect), \(show)", "['d', 'out']"),
    ("no-source", "{'id': 'in', 'type': 'source', 'off': true, 'set': {'v': ['clip.mp4']}}, \(show)", "['in', 'out']"),
    ("many-sources", "\(source), {'id': 'b', 'type': 'source', 'set': {'v': ['clip.mp4']}}, \(show)", "['in', 'out'], ['b', 'out']"),
    ("many-shows", "\(source), \(show), {'id': 'b', 'type': 'show'}", "['in', 'out'], ['in', 'b']"),
    ("loop", "\(source), {'id': 'a', 'type': 'filter'}, {'id': 'b', 'type': 'filter'}, \(show)", "['in', 'a'], ['a', 'b'], ['b', 'a'], ['b', 'out']"),
    ("no-input", "\(source), \(detect), \(show)", "['d', 'out']"),
    ("needs-things", "\(source), {'id': 't', 'type': 'track'}, \(show)", "['in', 't'], ['t', 'out']"),
    ("needs-things", "\(source), {'id': 'd', 'type': 'detect', 'off': true}, {'id': 't', 'type': 'track'}, \(show)", "['in', 'd'], ['d', 't'], ['t', 'out']"),
    ("needs-id", "\(source), \(detect), {'id': 'l', 'type': 'line'}, \(show)", "['in', 'd'], ['d', 'l'], ['l', 'out']"),
    ("name-twice", "\(source), \(detect), {'id': 'a', 'type': 'zone'}, {'id': 'b', 'type': 'zone'}, \(show)", "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
    ("name-twice", "\(source), \(detect), {'id': 'a', 'type': 'count'}, {'id': 'b', 'type': 'count'}, \(show)", "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
    ("track-twice", "\(source), \(detect), {'id': 't', 'type': 'track'}, {'id': 'u', 'type': 'track'}, \(show)", "['in', 'd'], ['d', 't'], ['t', 'u'], ['u', 'out']"),
    ("unknown-node", "\(source), {'id': 'x', 'type': 'magic'}, \(show)", "['in', 'x'], ['x', 'out']"),
    ("unknown-setting", "\(source), {'id': 'd', 'type': 'detect', 'set': {'colour': 1}}, \(show)", "['in', 'd'], ['d', 'out']"),
    ("bad-setting", "\(source), {'id': 'd', 'type': 'detect', 'set': {'s': 7}}, \(show)", "['in', 'd'], ['d', 'out']"),
    ("unknown-value", "\(source), \(detect), {'id': 'f', 'type': 'filter', 'set': {'if': [{'f': 'widht', 'op': '>=', 'v': 4}]}}, \(show)", "['in', 'd'], ['d', 'f'], ['f', 'out']"),
    ("bad-wire", "\(source), \(show)", "['in', 'out'], ['in', 'x']"),
    ("no-effect", "\(source), \(detect), \(show)", "['in', 'd'], ['in', 'out']"),
    ("no-effect", "\(source), \(detect)", "['in', 'd']"),
    ("choose-one", "\(source), \(detect), {'id': 'a', 'type': 'detect'}, {'id': 'b', 'type': 'detect'}, {'id': 'r', 'type': 'readtext'}, \(show)", "['in', 'd'], ['d', 'a'], ['d', 'b'], ['a', 'r'], ['b', 'r'], ['r', 'out']"),
  ]

  @Test(arguments: broken.indices)
  func oneClickAndItIsGone(_ i: Int) async throws {
    let (code, nodes, wires) = Self.broken[i]
    let catalog = try await engine.catalog()
    let before = try flow(nodes, wires)
    let issues = await engine.look(at: before, folder: folder).issues
    let issue = try #require(issues.first { $0.code == code }, "\(issues)")
    let fix = try #require(issue.fix)
    #expect(fix.changesFlow)
    var after = before
    after.apply(fix, to: issue.node, catalog: catalog)
    #expect(after != before)
    let left = await engine.look(at: after, folder: folder).issues
    #expect(!left.contains { $0.code == code && $0.node == issue.node }, "\(left)")
    #expect(after.nodes.allSatisfy { after.places[$0.id] != nil })
  }

  @Test func unreadableIsAnIssue() async {
    let flow = Flow(nodes: [Node(id: "a:b", type: "show")])
    let report = await engine.look(at: flow, folder: folder)
    #expect(!report.issues.isEmpty)
  }

  @Test func reportSaysWhatIsThere() async throws {
    let flow = try flow("\(source), \(detect), {'id': 't', 'type': 'track'}", "['in', 'd'], ['d', 't']")
    let report = await engine.look(at: flow, folder: folder)
    #expect(report.nodes["in"]?.after == [])
    #expect(report.nodes["t"]?.before == ["things"] && report.nodes["t"]?.after == ["things", "id"])
  }

  /// The same as the command line, which is what "ready" means.
  @Test(arguments: ["flow_plates.json", "flow_cars_plates.json"])
  func sameAsTheCommand(name: String) async throws {
    let repo = URL(filePath: #filePath).appending(path: "../../../..").standardizedFileURL
    let url = repo.appending(path: "configs/\(name)")
    let file = try FlowFile(reading: url)
    let issues = await engine.look(at: file.flow, folder: url.deletingLastPathComponent()).issues

    let process = Process()
    let pipe = Pipe()
    process.executableURL = repo.appending(path: "build/tools/mlstream-flow")
    process.arguments = [url.path(percentEncoded: false), "--check"]
    process.standardError = pipe
    try process.run()
    let said = String(decoding: try pipe.fileHandleForReading.readToEnd() ?? Data(), as: UTF8.self)
    process.waitUntilExit()
    let lines = said.split(separator: "\n").filter { $0.hasSuffix("]") }
    #expect(lines.count == issues.count, "\(said)")
    for issue in issues {
      #expect(lines.contains { $0.hasSuffix("[\(issue.code)]") && $0.contains(issue.text) })
    }
  }
}
