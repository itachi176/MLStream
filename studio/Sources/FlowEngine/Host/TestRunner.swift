import FlowModel
import Foundation

/// Runs tests in a mlstream-host that stays for the next one.
actor TestRunner {
  private struct Host {
    let process: HostProcess
    let receiver: PictureReceiver
    let log: TestLog
  }

  /// 400 MB: 2 seconds of 1080p need 190.
  private let room: Int
  private var host: Host?
  /// One after the other: the host runs one flow.
  private var last: Task<Void, Never>?

  private let passwords: any PasswordStore

  init(room: Int = 400_000_000, passwords: any PasswordStore) {
    self.room = room
    self.passwords = passwords
  }

  /// A cancelled test gives what it has found so far.
  func test(
    _ flow: Flow, folder: URL, part: TestPart,
    progress: @escaping @MainActor @Sendable (Int) -> Void
  ) async -> TestResult {
    let before = last
    let work = Task { () -> TestResult in
      await before?.value
      if Task.isCancelled { return TestResult() }
      do throws(HostProblem) {
        return try await run(flow, folder, part, progress)
      } catch {
        return TestResult(problem: error)
      }
    }
    last = Task { _ = await work.value }
    return await withTaskCancellationHandler {
      await work.value
    } onCancel: {
      work.cancel()
    }
  }

  private func run(
    _ flow: Flow, _ folder: URL, _ part: TestPart,
    _ progress: @MainActor @Sendable (Int) -> Void
  ) async throws(HostProblem) -> TestResult {
    let host = try await ready()
    host.log.clear()
    await host.process.tell(passwords, for: flow.json)
    let command = JSONObject([
      ("do", "test"), ("flow", flow.json), ("dir", .string(folder.path(percentEncoded: false))),
      ("source", .number(Double(part.source))), ("from", .number(part.from)),
      ("to", .number(part.to)),
    ])
    // models that it has never seen are prepared first
    let (n, answer) = try await host.process.ask(command, within: .seconds(120))
    defer { host.log.clear() }
    if answer["is"]?.stringValue == "error" {
      var result = host.log.result(n)
      if !result.issues.contains(where: { !$0.isWarning }) {
        result.issues.append(Issue(code: "failed", text: answer["text"]?.stringValue ?? ""))
      }
      return result
    }

    var isStopping = false
    var ended: ContinuousClock.Instant?
    while true {
      let now = host.log.progress(n)
      if now.hasEnded {
        ended = ended ?? .now
        // pictures take another way and may come a little later
        if now.isComplete || .now - ended! > .seconds(2) { break }
      } else if let problem = await host.process.ended {
        self.host = nil
        var result = host.log.result(n)
        result.problem = problem
        return result
      } else if now.silence > .seconds(60) {
        self.host = nil
        await host.process.giveUp()
        continue
      }
      if Task.isCancelled, !isStopping {
        isStopping = true
        // not in this task, where nothing waits any more
        let stop = Task { () -> Bool in
          (try? await host.process.ask(JSONObject([("do", "stop")]), within: .seconds(15))) != nil
        }
        if await !stop.value { continue }
        // nothing comes after the answer
        return host.log.result(n)
      }
      await progress(now.images)
      await pause()
    }
    return host.log.result(n)
  }

  /// Also in a cancelled task.
  private func pause() async {
    await Task.detached { try? await Task.sleep(for: .milliseconds(25)) }.value
  }

  private func ready() async throws(HostProblem) -> Host {
    if let host, await host.process.ended == nil { return host }
    let log = TestLog(room: room)
    let receiver = try PictureReceiver { log.take($0) }
    let process = try HostProcess(try HostFiles.find(), pictures: receiver.name) { log.take($0) }
    let new = Host(process: process, receiver: receiver, log: log)
    host = new
    return new
  }

  /// For tests: the process that runs the flow.
  var processNumber: Int32? { get async { await host?.process.processNumber } }
}
