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

  public var title: String {
    switch code {
    case .flowUnreadable: "This file cannot be opened"
    case .flowNewer: "This flow comes from a newer version"
    case .flowChanged: "Another program changed this file"
    case .saveFailed: "The flow was not saved"
    case .folderFailed: "The folder was not made"
    case .engineMissing: "A part of MLStream is missing"
    }
  }

  public var help: String {
    switch code {
    case .flowUnreadable: "Choose another file, or repair this one in a text editor."
    case .flowNewer: "Get the newest MLStream Studio to open it."
    case .flowChanged: "Save your version over it, or open the version in the file."
    case .saveFailed: "Save it in another place. Your changes are still here."
    case .folderFailed: "Save somewhere else."
    case .engineMissing: "Build the engine again, then start the app again."
    }
  }
}
