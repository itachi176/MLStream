import FlowEngine
import FlowModel
import Foundation

/// What goes wrong in the app itself. The texts of the engine's issues are in
/// its catalog.
public struct AppIssue: Error, Sendable, Equatable, Identifiable {
  public enum Code: String, Sendable, CaseIterable {
    case flowUnreadable = "flow-unreadable"
    case flowNewer = "flow-newer"
    case flowChanged = "flow-changed"
    case saveFailed = "save-failed"
    case folderFailed = "folder-failed"
    case engineMissing = "engine-missing"
    case hostDied = "host-died"
    case hostSilent = "host-silent"
    case hostOld = "host-old"
    case keychainRefused = "keychain-refused"
  }

  public var id: String { code.rawValue + detail }
  public let code: Code
  /// File, line, the words of the system.
  public let detail: String

  public init(_ code: Code, _ detail: String) {
    self.code = code
    self.detail = detail
  }

  init(_ problem: Flow.Problem, file: URL) {
    switch problem {
    case .newer: self.init(.flowNewer, file.lastPathComponent)
    case .unreadable(let text, let line):
      let place = line.map { ", line \($0)" } ?? ""
      self.init(.flowUnreadable, "\(file.lastPathComponent)\(place): \(text)")
    }
  }

  init(_ problem: HostProblem) {
    switch problem {
    case .missing(let text): self.init(.engineMissing, text)
    case .died: self.init(.hostDied, "")
    case .silent: self.init(.hostSilent, "")
    case .old: self.init(.hostOld, "")
    }
  }

  public var title: String {
    switch code {
    case .flowUnreadable: "This file cannot be opened"
    case .flowNewer: "This flow comes from a newer version"
    case .flowChanged: "Another program changed this file"
    case .saveFailed: "The flow was not saved"
    case .folderFailed: "The folder was not made"
    case .engineMissing: "A part of MLStream is missing"
    case .hostDied: "The engine stopped"
    case .hostSilent: "The engine does not answer"
    case .hostOld: "The engine is from another version"
    case .keychainRefused: "The password was not saved"
    }
  }

  public var help: String {
    switch code {
    case .flowUnreadable: "Choose another file, or repair this one in a text editor."
    case .flowNewer: "Get the newest MLStream Studio to open it."
    case .flowChanged: "Save your version over it, or open the version in the file."
    case .saveFailed: "Save it in another place. Your changes are still here."
    case .folderFailed: "Save somewhere else."
    case .engineMissing, .hostOld:
      "Install MLStream Studio again, then start it again."
    case .keychainRefused:
      "The keychain of this Mac did not take it. Unlock it in Keychain Access, then enter the password again."
    case .hostDied, .hostSilent: "Your flow is safe. Try again."
    }
  }
}
