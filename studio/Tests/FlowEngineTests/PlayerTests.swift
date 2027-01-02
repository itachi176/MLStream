import FlowModel
import Foundation
import Synchronization
import Testing

@testable import FlowEngine

/// Flows that run as they will be used, in the real mlstream-host.
@Suite(.serialized) struct PlayerTests {
  private let passwords = MemoryPasswords()
  private let engine: LiveEngine
  private let folder = URL.temporaryDirectory.appending(path: "studio play \(UUID().uuidString)")
  private static let repo = URL(filePath: #filePath).appending(path: "../../../..")
    .standardizedFileURL

  init() throws {
    engine = LiveEngine(passwords: passwords)
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try TestRunTests.run(
      "/opt/homebrew/bin/gst-launch-1.0",
      [
        "-q", "videotestsrc", "num-buffers=60", "!",
        "video/x-raw,width=320,height=240,framerate=30/1", "!", "vtenc_h264", "!", "h264parse",
        "!", "mp4mux", "!", "filesink",
        "location=\(folder.appending(path: "a.mp4").path(percentEncoded: false))",
      ])
  }

  private func flow(_ source: String) throws -> Flow {
    try Flow(
      text: """
        {"version": 1, "nodes": [
          {"id": "in", "type": "source", "set": \(source)},
          {"id": "py", "type": "python", "set": {"code":
            "n = 0\\ndef run(rows, values):\\n  global n\\n  n += 1\\n  values['n'] = n\\n  return rows\\n",
            "gives": [{"name": "n", "type": "number", "of": "image"}]}},
          {"id": "save", "type": "save", "set": {"file": "a.csv"}},
          {"id": "show", "type": "show"}],
         "wires": [["in", "py"], ["py", "save"], ["py", "show"]]}
        """)
  }

  private static let once = #"{"v": ["a.mp4"], "end": "stop"}"#
  private static let again = #"{"v": ["a.mp4"]}"#

  @Test(.timeLimit(.minutes(1))) func runsToTheEnd() async throws {
    let screen = PlayScreen()
    let player = engine.play(try flow(Self.once), folder: folder, on: screen)
    var all: [PlayEvent] = []
    for await event in player.events { all.append(event) }
    #expect(all.contains(.started) && all.last == .ended(.done), "\(all)")
    let done = all.compactMap { if case .did(let did) = $0 { did } else { nil } }.last
    #expect(done?.node == "save" && done?.count == 60)
    #expect(done?.file?.lastPathComponent == "a.csv")
    #expect((done?.rows.count ?? 0) > 0)
    #expect(screen.count > 50)
    let text = try String(contentsOf: folder.appending(path: "a.csv"), encoding: .utf8)
    #expect(text.split(separator: "\n").count == 61)
    let stats = all.compactMap { if case .stats(let s) = $0 { s } else { nil } }
    #expect(stats.contains { ($0.times["py"] ?? 0) > 0 && $0.images.count == 1 })
  }

  @Test(.timeLimit(.minutes(1))) func takesSettingsWhileItRuns() async throws {
    let player = engine.play(try flow(Self.again), folder: folder, on: PlayScreen())
    var hasStarted = false
    for await event in player.events {
      guard event == .started else { continue }
      hasStarted = true
      #expect(await player.set("show", JSONObject([("thick", .number(6))])) == .used)
      #expect(await player.set("show", JSONObject([("thick", .null)])) == .used)
      #expect(await player.set("in", JSONObject([("size", .string("720p"))])) == .later)
      #expect(await player.set("in", JSONObject([("size", .null)])) == .used)
      guard case .refused = await player.set("show", JSONObject([("thick", .number(900))])) else {
        Issue.record("not refused")
        break
      }
      break
    }
    #expect(hasStarted)
    await player.stop()
    await player.stop()
    #expect(await player.set("show", JSONObject([("thick", .number(6))])) == .later)
  }

  @Test(.timeLimit(.minutes(1))) func stopsAndSaysSo() async throws {
    let player = engine.play(try flow(Self.again), folder: folder, on: PlayScreen())
    var last: PlayEvent?
    for await event in player.events {
      if event == .started { Task { await player.stop() } }
      last = event
    }
    #expect(last == .ended(.stopped))
    // at once, while it is still loading
    let second = engine.play(try flow(Self.again), folder: folder, on: PlayScreen())
    await second.stop()
    for await event in second.events { last = event }
    #expect(last == .ended(.stopped))
  }

  @Test(.timeLimit(.minutes(1))) func aKilledHostIsTold() async throws {
    let player = engine.play(try flow(Self.again), folder: folder, on: PlayScreen())
    var last: PlayEvent?
    for await event in player.events {
      if event == .started {
        kill(try #require(await (player as? FlowPlayer)?.processNumber), SIGKILL)
      }
      last = event
    }
    #expect(last == .ended(.host(.died)))
  }

  /// Nobody holds it: the process must not stay.
  @Test(.timeLimit(.minutes(1))) func goesWithItsOwner() async throws {
    var player: (any Player)? = engine.play(try flow(Self.again), folder: folder, on: PlayScreen())
    var number: pid_t = 0
    for await event in player!.events where event == .started {
      number = try #require(await (player as? FlowPlayer)?.processNumber)
      break
    }
    try #require(number > 0)
    player = nil
    for _ in 0..<300 where kill(number, 0) == 0 { try await Task.sleep(for: .milliseconds(50)) }
    #expect(kill(number, 0) != 0)
  }

  @Test(.timeLimit(.minutes(1))) func anErrorAtTheStart() async throws {
    let player = engine.play(
      try flow(#"{"v": ["gone.mp4"]}"#), folder: folder, on: PlayScreen())
    var all: [PlayEvent] = []
    for await event in player.events { all.append(event) }
    #expect(all.last == .ended(.error))
    guard case .issue(let issue) = all.first else {
      Issue.record("\(all)")
      return
    }
    #expect(issue.code == "file-missing")
  }

  // MARK: Cameras

  /// The password goes to the host through its input: nobody can see it there.
  @Test(.timeLimit(.minutes(1))) func aCameraWithAPassword() async throws {
    let secret = "S3cr/t@\(UUID().uuidString.prefix(8))"
    let server = Process()
    server.executableURL = Self.repo.appending(path: "build/tools/rtsp-test-server")
    server.arguments = ["--port", "8598", "--login", "me:\(secret)", "test"]
    server.standardOutput = FileHandle.nullDevice
    server.standardError = FileHandle.nullDevice
    try server.run()
    defer { server.terminate() }
    try await Task.sleep(for: .seconds(1.5))
    let address = "rtsp://me@127.0.0.1:8598/cam0"
    let flow = try flow(#"{"from": "rtsp", "url": ["\#(address)"]}"#)

    // without it
    do {
      _ = try await engine.still(of: .camera(address), at: 0)
      Issue.record("no password was needed")
    } catch {
      guard case .issue(let issue) = error else { throw error }
      #expect(issue.code == "camera-password" && issue.fix == .password(source: 0))
    }
    passwords.set(secret, for: CameraLogin(user: "me", host: "127.0.0.1"))
    #expect(try await engine.still(of: .camera(address), at: 0).size.width == 640)
    let test = await engine.test(flow, folder: folder, part: TestPart(seconds: 1)) { _ in }
    #expect(test.images.count > 5)

    let screen = PlayScreen()
    let player = engine.play(flow, folder: folder, on: screen)
    var said = ""
    for await event in player.events {
      said += "\(event)"
      guard case .stats(let stats) = event, stats.images.first ?? 0 > 30 else { continue }
      #expect((stats.delay ?? 9) < 2)
      break
    }
    #expect(screen.count > 10)
    let number = try #require(await (player as? FlowPlayer)?.processNumber)
    let seen = try TestRunTests.run("/bin/ps", ["-E", "-ww", "-o", "command=", "-p", "\(number)"])
    #expect(seen.contains("mlstream-host"))
    await player.stop()
    for text in [said, seen, flow.text] {
      #expect(!text.contains(secret) && !text.contains("S3cr"))
    }
  }

  /// In the real keychain, and gone again.
  @Test func theKeychain() throws {
    let store = KeychainPasswords()
    let login = CameraLogin(user: "me", host: "\(UUID().uuidString).invalid")
    defer { try? store.set(nil, for: login) }
    #expect(try store.password(for: login) == nil)
    try store.set("a b@/ü", for: login)
    #expect(try store.password(for: login) == "a b@/ü")
    try store.set("new", for: login)
    #expect(try store.password(for: login) == "new")
    #expect(try store.password(for: CameraLogin(user: "you", host: login.host)) == nil)
    try store.set(nil, for: login)
    try store.set(nil, for: login)
    #expect(try store.password(for: login) == nil)
  }
}
