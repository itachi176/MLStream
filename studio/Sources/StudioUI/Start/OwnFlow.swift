import FlowModel
import Foundation

/// A flow of the user on Home: a file, an open flow, or both.
@MainActor
struct OwnFlow: Identifiable {
  let entry: ShelfEntry?
  /// It is open, and may be newer than its file.
  let document: FlowDocument?

  nonisolated let id: String

  init(_ document: FlowDocument) {
    entry = nil
    self.document = document
    id = document.id.uuidString
  }

  init(_ entry: ShelfEntry, _ document: FlowDocument?) {
    self.entry = entry
    self.document = document
    id = entry.url.path(percentEncoded: false)
  }

  var title: String { document?.title ?? entry?.title ?? "" }

  var types: [String] {
    guard let flow = document?.flow else { return entry?.types ?? [] }
    return flow.inOrder.compactMap { flow[$0]?.type }
  }

  var tag: FlowTag? {
    if let document {
      return document.play.isRunning ? .running : document.isSaved ? nil : .notSaved
    }
    return switch entry?.state {
    case .missing: .missing
    case .unreadable: .unreadable
    default: nil
    }
  }

  /// In English, as all of the app.
  var say: String {
    guard let entry else { return "Open, but not in a file yet" }
    if entry.state == .missing, document == nil { return "Moved or deleted. Click to find it" }
    guard let changed = entry.changed else { return entry.url.lastPathComponent }
    if Date.now.timeIntervalSince(changed) < 60 { return "Edited just now" }
    let style = Date.RelativeFormatStyle(
      presentation: .named, locale: Locale(identifier: "en_US"))
    return "Edited \(changed.formatted(style))"
  }
}

extension Workspace {
  /// First what would be lost, then the files, the last used first.
  var ownFlows: [OwnFlow] {
    documents.filter { $0.file == nil && !$0.isUntouched }.reversed().map { OwnFlow($0) }
      + shelf.entries.map { OwnFlow($0, document(of: $0.url)) }
  }

  func open(_ own: OwnFlow) {
    if let document = own.document {
      current = document
    } else if let entry = own.entry {
      open(entry.url)
    }
  }

  /// A file next to it, as it is in the app now.
  func duplicate(_ own: OwnFlow) {
    guard let url = own.entry?.url else { return }
    var open = own.document?.file
    if open == nil {
      do { open = try FlowFile(reading: url) } catch {
        problem = AppIssue(error, file: url)
      }
    }
    guard let file = open else { return }
    do {
      shelf.put(try file.duplicate(own.document?.flow ?? file.flow).url)
      shelf.look()
    } catch {
      if case .failed(let text) = error { problem = AppIssue(.saveFailed, text) }
    }
  }

  /// The user has shown where a file is now.
  func found(_ old: URL, at new: URL) {
    shelf.remove(old)
    open(new)
  }
}
