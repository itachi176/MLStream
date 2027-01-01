import FlowEngine
import FlowModel
import Foundation
import Observation

/// Is there a password for a camera? The passwords themselves stay where they
/// are kept.
@MainActor @Observable
final class CameraPasswords {
  @ObservationIgnored private let store: any PasswordStore
  private var known: [CameraLogin: Bool] = [:]

  init(store: any PasswordStore) { self.store = store }

  func has(_ login: CameraLogin?) -> Bool { login.flatMap { known[$0] } ?? false }

  /// One that cannot be read counts as none: the camera will say so.
  func look(for login: CameraLogin?) async {
    guard let login, known[login] == nil else { return }
    let found = await Task.detached { [store] in (try? store.password(for: login)) != nil }.value
    known[login] = known[login] ?? found
  }

  /// nil: done. An empty password removes it.
  func set(_ password: String, for login: CameraLogin) async -> AppIssue? {
    let problem = await Task.detached { [store] () -> PasswordProblem? in
      do throws(PasswordProblem) {
        try store.set(password.isEmpty ? nil : password, for: login)
        return nil
      } catch { return error }
    }.value
    if let problem { return AppIssue(.keychainRefused, problem.text) }
    known[login] = !password.isEmpty
    return nil
  }
}

extension FlowDocument {
  /// Returns whether it is kept now.
  @discardableResult
  func keep(_ password: String, for login: CameraLogin) async -> Bool {
    if let issue = await passwords.set(password, for: login) {
      problem = issue
      return false
    }
    if play.isRunning, flow.json.cameras.contains(where: { $0.login == login }) {
      play.needsRestart = true
    }
    return true
  }
}
