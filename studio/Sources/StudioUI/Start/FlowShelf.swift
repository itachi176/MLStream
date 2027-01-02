import FlowModel
import Foundation
import Observation

/// The flows of the user for Home. Files are read beside the window: a slow
/// disk, or a question of macOS, does not stop it.
@MainActor @Observable
final class FlowShelf {
  private(set) var entries: [ShelfEntry]
  @ObservationIgnored private let shelf: Shelf
  @ObservationIgnored private var looking: Task<Void, Never>?
  /// The list could not be written.
  @ObservationIgnored var onProblem: (String) -> Void = { _ in }

  init(_ shelf: Shelf) {
    self.shelf = shelf
    entries = shelf.load().map(ShelfEntry.init)
  }

  /// Used just now: it goes to the front.
  func put(_ url: URL) {
    let url = url.standardizedFileURL
    let old = entries.first { $0.url == url }
    if let old, old == entries.first { return }
    entries.removeAll { $0.url == url }
    entries.insert(old ?? ShelfEntry(url), at: 0)
    keep()
  }

  /// The file stays where it is.
  func remove(_ url: URL) {
    entries.removeAll { $0.url == url.standardizedFileURL }
    keep()
  }

  /// Files may be new, changed or gone.
  func look() {
    looking?.cancel()
    let urls = entries.map(\.url)
    looking = Task {
      let read = await Task.detached { urls.map(ShelfEntry.read) }.value
      guard !Task.isCancelled else { return }
      let new = Dictionary(read.map { ($0.url, $0) }) { a, _ in a }
      let all = entries.map { new[$0.url] ?? $0 }
      if all != entries { entries = all }
    }
  }

  /// For tests: wait for the files.
  func settle() async { await looking?.value }

  private func keep() {
    do { try shelf.save(entries.map(\.url)) } catch { onProblem(error.localizedDescription) }
  }
}
