import FlowModel
import Foundation

/// A running mlstream-host. Its protocol is at the top of
/// tools/mlstream-host.c.
actor HostProcess {
  private static let protocolNumber = 1.0

  private let process = Process()
  private let input: FileHandle
  private let onEvent: @Sendable (JSONObject) -> Void
  private let onEnd: @Sendable (HostProblem) -> Void
  private var number = 0
  private var waiting: [Int: CheckedContinuation<JSONObject, any Error>] = [:]
  private(set) var ended: HostProblem?

  /// `onEvent`: rows, stats, issues and ends of flows, in their order. `onEnd`:
  /// it is gone, and was not told to go.
  init(
    _ files: HostFiles, pictures: String?,
    onEnd: @escaping @Sendable (HostProblem) -> Void = { _ in },
    onEvent: @escaping @Sendable (JSONObject) -> Void
  ) throws(HostProblem) {
    let (toHost, fromHost) = (Pipe(), Pipe())
    self.onEvent = onEvent
    self.onEnd = onEnd
    input = toHost.fileHandleForWriting
    process.executableURL = files.program
    process.arguments = pictures.map { ["--pictures", $0] } ?? []
    process.environment = files.environment
    process.standardInput = toHost
    process.standardOutput = fromHost
    process.standardError = FileHandle.nullDevice
    // writing to a dead process is an error, not the end of this one
    _ = fcntl(input.fileDescriptor, F_SETNOSIGPIPE, 1)
    do { try process.run() } catch { throw .missing(error.localizedDescription) }

    let (lines, feed) = AsyncStream.makeStream(of: JSONObject.self)
    let output = fromHost.fileHandleForReading
    Thread.detachNewThread { Self.read(output, into: feed) }
    Task { [weak self] in
      for await line in lines { await self?.take(line) }
      await self?.end(.died)
    }
  }

  /// The end of its input tells it to finish its files and go.
  deinit { try? input.close() }

  /// Sends a command and waits for its answer, also if it is "error".
  func ask(_ command: JSONObject, within time: Duration) async throws(HostProblem) -> (
    n: Int, answer: JSONObject
  ) {
    if let ended { throw ended }
    number += 1
    let n = number
    var command = command
    command["n"] = .number(Double(n))
    let line = Data((JSONValue.object(command).text + "\n").utf8)
    let clock = Task { [weak self] in
      try await Task.sleep(for: time)
      await self?.end(.silent)
    }
    defer { clock.cancel() }
    do {
      return (
        n,
        try await withCheckedThrowingContinuation { continuation in
          waiting[n] = continuation
          do { try input.write(contentsOf: line) } catch { end(.died) }
        }
      )
    } catch {
      throw error as? HostProblem ?? .died
    }
  }

  /// It has said nothing for too long.
  func giveUp() { end(.silent) }

  var processNumber: Int32 { process.processIdentifier }

  private func take(_ line: JSONObject) {
    switch line["is"]?.stringValue {
    case "hello":
      if line["protocol"]?.doubleValue != Self.protocolNumber { end(.old) }
    case "started", "probed", "ok", "error":
      if let n = line["n"]?.doubleValue {
        waiting.removeValue(forKey: Int(n))?.resume(returning: line)
      }
    default: onEvent(line)
    }
  }

  private func end(_ why: HostProblem) {
    guard ended == nil else { return }
    ended = why
    if why != .died { process.terminate() }
    for continuation in waiting.values { continuation.resume(throwing: why) }
    waiting = [:]
    onEnd(why)
  }

  /// One JSON object a line, until the process is gone.
  private static func read(_ file: FileHandle, into feed: AsyncStream<JSONObject>.Continuation) {
    var rest = Data()
    var buffer = [UInt8](repeating: 0, count: 1 << 16)
    while true {
      // FileHandle would wait until the buffer is full
      let count = Darwin.read(file.fileDescriptor, &buffer, buffer.count)
      if count < 0 && errno == EINTR { continue }
      if count <= 0 { break }
      rest.append(contentsOf: buffer[..<count])
      while let end = rest.firstIndex(of: 0x0A) {
        let line = String(decoding: rest[rest.startIndex..<end], as: UTF8.self)
        rest.removeSubrange(rest.startIndex...end)
        if let object = (try? JSONValue(parsing: line))?.objectValue { feed.yield(object) }
      }
    }
    feed.finish()
  }
}
