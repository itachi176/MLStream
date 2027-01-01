import CryptoKit
import Foundation
import Synchronization

/// Code that the user wrote here or allowed to run. A flow from somewhere else
/// can have code that does anything to this Mac.
public final class TrustedCode: Sendable {
  private struct State {
    var known: Set<String> = []
    var kept: Set<String> = []
  }

  /// nil: forgotten at the end, for tests.
  private let url: URL?
  private let state: Mutex<State>

  public init(folder: URL? = nil) {
    url = folder?.appending(path: "trusted-code.json")
    let text = url.flatMap { try? String(contentsOf: $0, encoding: .utf8) }
    let list = text.flatMap { try? JSONValue(parsing: $0) }?.arrayValue ?? []
    let known = Set(list.compactMap(\.stringValue))
    state = Mutex(State(known: known, kept: known))
  }

  public static var standard: TrustedCode {
    TrustedCode(folder: URL.applicationSupportDirectory.appending(path: "MLStream Studio"))
  }

  public func contains(_ code: String) -> Bool {
    state.withLock { $0.known.contains(Self.mark(code)) }
  }

  public func add(_ code: String) {
    state.withLock { _ = $0.known.insert(Self.mark(code)) }
  }

  /// For the next start of the app: only codes that are in use, not each
  /// letter that was typed. Without it the app asks once more.
  public func keep(_ codes: [String]) {
    let list: [String]? = state.withLock { state in
      let new = state.kept.union(codes.map(Self.mark).filter(state.known.contains))
      guard new != state.kept else { return nil }
      state.kept = new
      return new.sorted()
    }
    guard let list, let url else { return }
    try? FileManager.default.createDirectory(
      at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try? Data(JSONValue.array(list.map(JSONValue.string)).text.utf8).write(
      to: url, options: .atomic)
  }

  private static func mark(_ code: String) -> String {
    SHA256.hash(data: Data(code.utf8)).map {
      String($0 >> 4, radix: 16) + String($0 & 15, radix: 16)
    }
    .joined()
  }
}
