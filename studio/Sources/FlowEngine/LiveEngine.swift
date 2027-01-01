import CMLFlow
import Dispatch
import FlowModel
import Foundation

/// libmlstreamflow, in this process: it only reads and checks here. Flows run
/// in mlstream-host.
public actor LiveEngine: Engine {
  public struct Failed: Error, Sendable { public let text: String }

  /// The engine may wait for a slow disk, so it has a queue of its own.
  private let queue = DispatchSerialQueue(label: "engine", qos: .userInitiated)
  public nonisolated var unownedExecutor: UnownedSerialExecutor { queue.asUnownedSerialExecutor() }

  private let stills: StillMaker
  let tests: TestRunner
  public nonisolated let passwords: any PasswordStore

  /// `room`: bytes of pictures that a test may keep.
  public init(room: Int = 400_000_000, passwords: any PasswordStore = KeychainPasswords()) {
    self.passwords = passwords
    stills = StillMaker(passwords: passwords)
    tests = TestRunner(room: room, passwords: passwords)
  }

  public nonisolated func play(_ flow: Flow, folder: URL, on screen: PlayScreen) -> any Player {
    FlowPlayer(flow, folder: folder, screen: screen, passwords: passwords)
  }

  public nonisolated func test(
    _ flow: Flow, folder: URL, part: TestPart,
    progress: @escaping @MainActor @Sendable (Int) -> Void
  ) async -> TestResult {
    await tests.test(flow, folder: folder, part: part, progress: progress)
  }

  /// Of the host that runs tests, if there is one.
  public var processNumber: pid_t? { get async { await tests.processNumber } }

  public nonisolated func still(of video: Video, at second: Double) async throws(StillProblem)
    -> Still
  {
    try await stills.still(of: video, at: second)
  }

  public func catalog() throws -> Catalog {
    guard let text = Self.take(ml_flow_catalog()), let json = try? JSONValue(parsing: text),
      let catalog = Catalog(json)
    else { throw Failed(text: "The list of nodes cannot be read.") }
    return catalog
  }

  public func look(at flow: Flow, folder: URL) -> FlowReport {
    var error: UnsafeMutablePointer<GError>?
    guard
      let handle = ml_flow_new_from_json(
        flow.json.text, folder.path(percentEncoded: false), &error)
    else {
      let text = error.map { String(cString: $0.pointee.message) } ?? ""
      g_clear_error(&error)
      return FlowReport(issues: [Issue(code: "failed", text: text)])
    }
    defer { ml_flow_free(handle) }
    return FlowReport(issues: Self.issues(handle), nodes: Self.nodes(handle))
  }

  private static func issues(_ handle: OpaquePointer) -> [Issue] {
    guard let array = ml_flow_check(handle) else { return [] }
    defer { g_ptr_array_unref(array) }
    return (0..<Int(array.pointee.len)).compactMap { i in
      array.pointee.pdata[i].map {
        Issue($0.assumingMemoryBound(to: MLFlowIssue.self).pointee)
      }
    }
  }

  private static func nodes(_ handle: OpaquePointer) -> [String: NodeReport] {
    guard let text = take(ml_flow_about(handle)),
      let about = (try? JSONValue(parsing: text))?.objectValue
    else { return [:] }
    return Dictionary(
      uniqueKeysWithValues: about.pairs.compactMap { pair in
        pair.value.objectValue.map { (pair.key, NodeReport($0)) }
      })
  }

  /// A text that we have to free.
  private static func take(_ text: UnsafeMutablePointer<CChar>?) -> String? {
    guard let text else { return nil }
    defer { g_free(text) }
    return String(cString: text)
  }
}

extension Issue {
  init(_ c: MLFlowIssue) {
    let string = { (p: UnsafePointer<CChar>?) in p.map { String(cString: $0) } }
    self.init(
      code: string(c.code) ?? "failed", text: string(c.text) ?? "", node: string(c.node),
      setting: string(c.setting), isWarning: c.warning != 0,
      source: c.source < 0 ? nil : Int(c.source),
      fix: string(c.fix).flatMap { try? JSONValue(parsing: $0) }.flatMap(Fix.init))
  }
}
