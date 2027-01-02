import FlowModel
import Foundation
import Testing

@testable import FlowEngine

/// Tests of flows in the real mlstream-host.
@Suite(.serialized) struct TestRunTests {
  private let engine = LiveEngine()
  private let folder = URL.temporaryDirectory.appending(path: "studio test \(UUID().uuidString)")

  init() throws {
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try Self.run(
      "/opt/homebrew/bin/gst-launch-1.0",
      [
        "-q", "videotestsrc", "num-buffers=90", "!",
        "video/x-raw,width=320,height=240,framerate=30/1", "!", "vtenc_h264", "!", "h264parse",
        "!", "mp4mux", "!", "filesink",
        "location=\(folder.appending(path: "a.mp4").path(percentEncoded: false))",
      ])
  }

  @discardableResult
  static func run(_ program: String, _ arguments: [String]) throws -> String {
    let (process, out) = (Process(), Pipe())
    process.executableURL = URL(filePath: program)
    process.arguments = arguments
    process.standardOutput = out
    process.standardError = FileHandle.nullDevice
    var environment = ProcessInfo.processInfo.environment
    environment["GST_PLUGIN_PATH"] = repo.appending(path: "build/plugins/mlstream").path()
    environment["MLSTREAM_ROOT"] = repo.path(percentEncoded: false)
    process.environment = environment
    try process.run()
    let data = out.fileHandleForReading.readDataToEndOfFile()
    process.waitUntilExit()
    return String(decoding: data, as: UTF8.self)
  }

  private static let repo = URL(filePath: #filePath).appending(path: "../../../..")
    .standardizedFileURL

  /// A source and things from Python, so no model is needed.
  private func flow(_ more: String = "", wires: String = "", code: String? = nil) throws -> Flow {
    let code =
      code ?? """
        n = 0
        def run(rows, values):
            global n
            n += 1
            values["n"] = n
            return rows
        """
    return try Flow(
      text: """
        {"version": 1, "nodes": [
          {"id": "in", "type": "source", "set": {"v": ["a.mp4", "gone.mp4"]}},
          {"id": "py", "type": "python", "set": {"code": \(JSONValue.string(code).text),
            "gives": [{"name": "n", "type": "number", "of": "image"}]}}\(more)],
         "wires": [["in", "py"]\(wires)]}
        """)
  }

  @Test(.timeLimit(.minutes(1))) func allImagesComeWithPictures() async throws {
    let flow = try flow()
    let result = await engine.test(
      flow, folder: folder, part: TestPart(from: 1, seconds: 1)
    ) { _ in }
    #expect(result.problem == nil)
    #expect(!result.issues.contains { !$0.isWarning }, "\(result.issues)")
    #expect(result.images.count == 30)
    #expect(result.images.allSatisfy { $0.picture?.size == CGSize(width: 320, height: 240) })
    #expect(abs((result.images.first?.time ?? 0) - 1) < 0.05)
    // the code has seen one image before, while the video was opened
    let counts = result.images.compactMap { $0.nodes["py"]?.values["n"]?.doubleValue }
    #expect(counts == (0..<30).map { Double($0) + (counts.first ?? 0) })
  }

  /// A test with little room keeps all rows, and pictures of the whole time.
  @Test(.timeLimit(.minutes(1))) func picturesHaveALimit() async throws {
    let small = LiveEngine(room: 25_000_000)
    let result = await small.test(
      try flow(), folder: folder, part: TestPart(seconds: 3)
    ) { _ in }
    #expect(result.images.count == 90)
    let pictures = result.images.compactMap(\.picture)
    #expect(pictures.reduce(0) { $0 + $1.bytes } <= 25_000_000)
    #expect(pictures.count >= 6)
    let kept = result.images.filter { $0.picture != nil }.map(\.number)
    #expect(kept.first == 0 && kept.last! > 75, "\(kept)")
  }

  @Test(.timeLimit(.minutes(1))) func theFirstPartRunsWhenTheRestIsWrong() async throws {
    let flow = try flow(
      #", {"id": "t", "type": "track"}, {"id": "s", "type": "show"}"#,
      wires: #", ["py", "t"], ["t", "s"]"#)
    let (part, problem) = await engine.partThatWorks(of: flow, folder: folder, source: 0)
    #expect(part?.nodes.map(\.id) == ["in", "py"])
    #expect(problem?.code == "needs-things" && problem?.node == "t")
    let result = await engine.test(
      try #require(part), folder: folder, part: TestPart(seconds: 0.5)
    ) { _ in }
    #expect(result.images.count == 15)
    // the other video is not there
    #expect(await engine.partThatWorks(of: flow, folder: folder, source: 1).part == nil)
  }

  @Test(.timeLimit(.minutes(1))) func saysWhatWentWrong() async throws {
    let bad = try flow(code: "def run(rows, values):\n    return nonsense\n")
    var result = await engine.test(bad, folder: folder, part: TestPart()) { _ in }
    let issue = try #require(result.issues.first { !$0.isWarning })
    #expect(issue.code == "code-error" && issue.node == "py")
    #expect(issue.fix == .show(setting: "code", line: 2), "\(issue)")

    result = await engine.test(try flow(), folder: folder, part: TestPart(from: 60)) { _ in }
    #expect(result.issues.contains { $0.code == "test-range" })
    result = await engine.test(try flow(), folder: folder, part: TestPart(seconds: 0.5)) { _ in }
    #expect(result.images.count == 15)
  }

  @Test(.timeLimit(.minutes(1))) func aKilledHostIsToldAndReplaced() async throws {
    let slow = try flow(
      code: "import time\ndef run(rows, values):\n    time.sleep(0.05)\n    return rows\n")
    let engine = engine
    let folder = folder
    let (seen, tell) = AsyncStream.makeStream(of: Int.self)
    let work = Task {
      await engine.test(slow, folder: folder, part: TestPart(seconds: 3)) { tell.yield($0) }
    }
    for await n in seen where n > 5 { break }
    kill(try #require(await engine.tests.processNumber), SIGKILL)
    let result = await work.value
    #expect(result.problem == .died)
    #expect(result.images.count > 5 && result.images.count < 90)
    let next = await engine.test(try flow(), folder: folder, part: TestPart(seconds: 0.5)) { _ in }
    #expect(next.problem == nil && next.images.count == 15)
  }

  @Test(.timeLimit(.minutes(1))) func canBeStopped() async throws {
    let slow = try flow(
      code: "import time\ndef run(rows, values):\n    time.sleep(0.05)\n    return rows\n")
    let engine = engine
    let folder = folder
    let (seen, tell) = AsyncStream.makeStream(of: Int.self)
    let work = Task {
      await engine.test(slow, folder: folder, part: TestPart(seconds: 3)) { tell.yield($0) }
    }
    for await n in seen where n > 5 { break }
    work.cancel()
    let result = await work.value
    #expect(result.problem == nil)
    #expect(result.images.count > 5 && result.images.count < 90)
    let next = await engine.test(try flow(), folder: folder, part: TestPart(seconds: 0.5)) { _ in }
    #expect(next.images.count == 15)
  }

  /// Cars and plates, with the models: the same numbers as the command line.
  @Test(
    .timeLimit(.minutes(3)),
    .enabled(
      if: FileManager.default.fileExists(
        atPath: repo.appending(path: "samples/deepstream/sample_720p.mp4").path())
        && FileManager.default.fileExists(
          atPath: repo.appending(path: "models/plate-384.mlpackage").path())
    ))
  func sameAsTheCommandLine() async throws {
    var flow = try Flow(
      text: String(
        contentsOf: Self.repo.appending(path: "configs/flow_cars_plates.json"), encoding: .utf8))
    let source = try #require(flow.nodes.first { $0.type == "source" })
    flow.set(
      "v", of: source.id,
      to: [.string(Self.repo.appending(path: "samples/deepstream/sample_720p.mp4").path())])
    let file = folder.appending(path: "cars.json")
    try Data(flow.text.utf8).write(to: file)
    let text = try Self.run(
      Self.repo.appending(path: "build/tools/mlstream-flow").path(),
      [file.path(percentEncoded: false), "--test", "5-7", "--rows"])
    let result = await engine.test(flow, folder: folder, part: TestPart(from: 5)) { _ in }
    #expect(result.images.count == 60)

    var lines: [String: [JSONObject]] = [:]
    for line in text.split(separator: "\n") {
      let o = try #require(try JSONValue(parsing: String(line)).objectValue)
      let key = "\(o["node"]!.stringValue!) \(Int(o["image"]!.doubleValue!))"
      lines[key, default: []].append(o)
    }
    var rows = 0
    for image in result.images {
      for (id, node) in image.nodes {
        let same = lines.removeValue(forKey: "\(id) \(image.number)") ?? []
        try #require(!same.isEmpty)
        let (into, out) = (
          same.flatMap { $0["in"]!.arrayValue! }, same.flatMap { $0["out"]!.arrayValue! }
        )
        #expect(node.input.map { JSONValue.object($0.json) } == into)
        #expect(node.output.map { JSONValue.object($0.json) } == out)
        #expect(node.values == same.last!["values"]!.objectValue!)
        rows += node.output.count
      }
    }
    #expect(lines.isEmpty && rows > 1000)
  }
}
