import CMLFlow
import FlowModel
import Foundation

/// One flow in one mlstream-host, from its start to its end.
actor FlowPlayer: Player {
  nonisolated let events: AsyncStream<PlayEvent>
  private let feed: AsyncStream<PlayEvent>.Continuation
  private let passwords: any PasswordStore
  private var process: HostProcess?
  private var receiver: PictureReceiver?
  private var isStopped = false
  private var hasEnded = false
  private var hasError = false

  init(_ flow: Flow, folder: URL, screen: PlayScreen, passwords: any PasswordStore) {
    (events, feed) = AsyncStream.makeStream()
    self.passwords = passwords
    Task {
      do throws(HostProblem) { try await start(flow, folder, screen) } catch {
        await end(.host(error))
      }
    }
  }

  private func start(_ flow: Flow, _ folder: URL, _ screen: PlayScreen) async throws(HostProblem) {
    let receiver = try PictureReceiver { picture in
      if Int(picture.about.kind) == Int(ML_PICTURE_SHOW.rawValue) { screen.take(picture.buffer) }
    }
    // in the order in which they come
    enum Heard {
      case event(JSONObject)
      case end(HostProblem)
    }
    let (heard, tell) = AsyncStream.makeStream(of: Heard.self)
    let process = try HostProcess(
      try HostFiles.find(), pictures: receiver.name, onEnd: { tell.yield(.end($0)) }
    ) { tell.yield(.event($0)) }
    self.receiver = receiver
    self.process = process
    Task { [weak self] in
      for await each in heard {
        switch each {
        case .event(let event): await self?.take(event)
        case .end(let problem): await self?.end(.host(problem))
        }
      }
    }
    await process.tell(passwords, for: flow.json)
    if isStopped { return end(.stopped) }
    // models that it has never seen are prepared first
    let (_, answer) = try await process.ask(
      JSONObject([
        ("do", "start"), ("flow", flow.json), ("dir", .string(folder.path(percentEncoded: false))),
        ("pictures", true),
      ]), within: .seconds(120))
    if answer["is"]?.stringValue == "error" {
      // mostly an issue has said the same, and more
      if !hasError {
        feed.yield(.issue(Issue(code: "failed", text: answer["text"]?.stringValue ?? "")))
      }
      end(.error)
    } else if !hasEnded {
      feed.yield(.started)
    }
  }

  private func take(_ event: JSONObject) {
    guard !hasEnded else { return }
    switch event["is"]?.stringValue {
    case "stats": feed.yield(.stats(PlayStats(event)))
    case "issue":
      guard let issue = Issue(event) else { return }
      hasError = hasError || !issue.isWarning
      feed.yield(.issue(issue))
    case "did": if let did = PlayDone(event) { feed.yield(.did(did)) }
    case "ended":
      switch event["why"]?.stringValue {
      case "done": end(.done)
      case "stopped": end(.stopped)
      default: end(.error)
      }
    default: break
    }
  }

  private func end(_ why: PlayEvent.End) {
    guard !hasEnded else { return }
    hasEnded = true
    feed.yield(.ended(why))
    feed.finish()
    // the end of its input: it goes
    process = nil
    receiver = nil
  }

  func set(_ node: String, _ settings: JSONObject) async -> SetAnswer {
    guard let process, !hasEnded else { return .later }
    let command = JSONObject([("do", "set"), ("node", .string(node)), ("set", .object(settings))])
    guard let (_, answer) = try? await process.ask(command, within: .seconds(30)) else {
      return .later
    }
    if answer["is"]?.stringValue == "error" { return .refused(answer["text"]?.stringValue ?? "") }
    return answer["restart"]?.boolValue == true ? .later : .used
  }

  func stop() async {
    isStopped = true
    guard let process, !hasEnded else { return }
    _ = try? await process.ask(JSONObject([("do", "stop")]), within: .seconds(130))
    // what it said before the answer is on its way
    try? await Task.sleep(for: .milliseconds(50))
    end(.stopped)
  }

  var processNumber: Int32? { get async { await process?.processNumber } }
}

extension HostProcess {
  /// The passwords of the cameras in there, before it looks for them. One that
  /// cannot be read is missing: the camera will say so.
  func tell(_ passwords: any PasswordStore, for value: JSONValue) async {
    var done: Set<CameraLogin> = []
    for address in value.cameras where address.password == nil {
      guard let login = address.login, done.insert(login).inserted,
        let password = try? passwords.password(for: login)
      else { continue }
      _ = try? await ask(
        JSONObject([
          ("do", "password"), ("host", .string("\(login.user)@\(login.host)")),
          ("password", .string(password)),
        ]), within: .seconds(150))
    }
  }
}
