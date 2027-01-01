import FlowModel
import Foundation
import Testing

@testable import FlowEngine

private let repo = URL(filePath: #filePath).appending(path: "../../../..").standardizedFileURL
private let environment = ProcessInfo.processInfo.environment
/// For the sample flow that reads plates: there is no video with plates here.
private let plates = environment["STUDIO_PLATES"]

/// The flows in App/Examples.
@Suite(.serialized) struct ExampleTests {
  private let engine = LiveEngine(passwords: MemoryPasswords())
  private let examples = Example.all(in: AppFiles.examples)

  @Test func onlyTheVideoIsMissing() async throws {
    #expect(
      examples.map(\.title) == [
        "Count cars", "Cars and plates", "People in an area", "Read text", "Send an alert",
      ])
    let catalog = try await engine.catalog()
    for example in examples {
      let issues = await engine.look(at: example.flow, folder: .temporaryDirectory).issues
      #expect(
        issues.filter { $0.code != "model-missing" }.map {
          "\($0.node ?? "").\($0.setting ?? "") \($0.code)"
        }
          == ["source.v empty"], "\(example.title): \(issues)")
      let guide = try #require(example.flow.guide)
      #expect(!guide.say.isEmpty && guide.steps.suffix(2).map(\.task) == [.test, .run])
      for case .set(let node, let key, _) in guide.steps.map(\.task) {
        let type = try #require(example.flow[node].flatMap { catalog[$0.type] })
        #expect(type.settings.contains { $0.key == key })
      }
      for node in example.flow.nodes {
        #expect(example.flow.places[node.id] != nil)
        let known = Set(catalog[node.type]?.settings.map(\.key) ?? [])
        #expect(Set(node.settings.keys).isSubset(of: known))
      }
    }
  }

  /// To the last byte: the file of the app, and that of `mlstream-flow`.
  @Test(
    .timeLimit(.minutes(5)),
    arguments: [
      (
        "1-count-cars", repo.appending(path: "samples/deepstream/sample_720p.mp4").path(),
        "cars.csv"
      ),
      ("2-cars-and-plates", plates ?? "", "plates.csv"),
    ].filter { FileManager.default.fileExists(atPath: $0.1) })
  func sameFileAsTheCommand(id: String, video: String, file: String) async throws {
    let folder = URL.temporaryDirectory.appending(path: "studio same \(UUID().uuidString)")
    var flow = try #require(examples.first { $0.id == id }).flow
    flow.set("v", of: "source", to: [.string(video)])
    flow.remove(["show"])
    var results: [Data] = []
    for name in ["app", "command"] {
      let place = folder.appending(path: name)
      try FileManager.default.createDirectory(at: place, withIntermediateDirectories: true)
      if name == "app" {
        let player = engine.play(flow, folder: place, on: PlayScreen())
        var last: PlayEvent?
        for await event in player.events { last = event }
        #expect(last == .ended(.done))
      } else {
        let url = place.appending(path: "flow.json")
        _ = try FlowFile.create(flow, at: url)
        try TestRunTests.run(
          repo.appending(path: "build/tools/mlstream-flow").path(),
          [url.path(percentEncoded: false)])
      }
      results.append(try Data(contentsOf: place.appending(path: file)))
    }
    #expect(results[0] == results[1])
    let lines = results[0].split(separator: UInt8(ascii: "\n")).count
    print("\(id): \(lines) lines")
    #expect(lines > 5)
    try? FileManager.default.removeItem(at: folder)
  }
}
