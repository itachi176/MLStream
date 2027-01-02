import FlowModel
import Synchronization

/// Where passwords of cameras are: never in the file of a flow. May take time,
/// so not from the main thread.
public protocol PasswordStore: Sendable {
  /// nil: there is none.
  func password(for login: CameraLogin) throws(PasswordProblem) -> String?
  /// nil removes it.
  func set(_ password: String?, for login: CameraLogin) throws(PasswordProblem)
}

/// In the words of the system.
public struct PasswordProblem: Error, Sendable, Equatable {
  public let text: String
  public init(text: String) { self.text = text }
}

/// Forgets them at the end: for tests.
public final class MemoryPasswords: PasswordStore {
  private let known = Mutex<[CameraLogin: String]>([:])

  public init() {}

  public func password(for login: CameraLogin) -> String? { known.withLock { $0[login] } }
  public func set(_ password: String?, for login: CameraLogin) {
    known.withLock { $0[login] = password }
  }
}
