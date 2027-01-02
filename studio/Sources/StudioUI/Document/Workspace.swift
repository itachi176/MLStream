import FlowEngine
import FlowModel
import Foundation
import Observation

/// Home, and the open flows: one tab each.
@MainActor @Observable
public final class Workspace {
  public private(set) var documents: [FlowDocument] = []
  /// nil: Home.
  public var current: FlowDocument?
  public var problem: AppIssue?
  /// Waits for an answer: save it, or not?
  public var closing: FlowDocument?
  /// Waits for an answer: another program changed the file.
  public var changed: FlowDocument?

  /// Sample flows for Home.
  public let examples: [Example]
  /// The flows of the user for Home.
  let shelf: FlowShelf

  let catalog: Catalog
  @ObservationIgnored private let engine: any Engine
  @ObservationIgnored private let drafts: Drafts
  @ObservationIgnored private let trusted: TrustedCode
  @ObservationIgnored private var keeping: Task<Void, Never>?

  public init(
    catalog: Catalog, engine: any Engine, drafts: Drafts = .standard,
    trusted: TrustedCode = .standard, examples: [Example] = []
  ) {
    self.examples = examples
    self.trusted = trusted
    self.catalog = catalog
    self.engine = engine
    self.drafts = drafts
    shelf = FlowShelf(Shelf(folder: drafts.folder))
    shelf.onProblem = { [weak self] in self?.problem = AppIssue(.saveFailed, $0) }
    for draft in drafts.load() { restore(draft) }
    current = nil
  }

  private func restore(_ draft: Drafts.Draft) {
    var file: FlowFile?
    if let url = draft.file {
      do { file = try FlowFile(reading: url) } catch {
        // the unsaved changes are worth more than the file
        if draft.flow == nil { return }
      }
    }
    guard let flow = draft.flow ?? file?.flow else { return }
    show(flow, file)
    if let file, !shelf.entries.contains(where: { $0.url == file.url.standardizedFileURL }) {
      shelf.put(file.url)
    }
  }

  // MARK: Tabs

  /// New flows that nobody has touched are not kept: their tabs would pile up.
  public func goHome() {
    current = nil
    documents.filter(\.isUntouched).forEach(remove)
  }

  /// In a tab of its own. Without a file it is a new one.
  func openTab(_ flow: Flow, _ file: FlowFile? = nil) {
    var flow = flow
    if file == nil {
      let title = flow.title(in: nil)
      let free = freeTitle(title)
      if free != title { flow.name = free }
    }
    show(flow, file, isNew: file == nil)
    if let file { shelf.put(file.url) }
    keep()
  }

  /// "New flow", "New flow 2", ...: cards and tabs can be told apart.
  private func freeTitle(_ title: String) -> String {
    let taken = Set(documents.map(\.title) + shelf.entries.map(\.title))
    var free = title
    var n = 2
    while taken.contains(free) {
      free = "\(title) \(n)"
      n += 1
    }
    return free
  }

  private func show(_ flow: Flow, _ file: FlowFile?, isNew: Bool = false) {
    let document = FlowDocument(
      flow: flow, file: file, isNew: isNew, catalog: catalog, engine: engine, trusted: trusted)
    document.onChange = { [weak self] in self?.keep() }
    document.onTest = { [weak self, weak document] in
      self?.documents.filter { $0 !== document }.forEach { $0.test.forgetPictures() }
    }
    documents.append(document)
    current = document
  }

  /// Home is one of them.
  public func step(_ step: Int) {
    let all = [nil] + documents
    let i = all.firstIndex { $0 === current } ?? 0
    current = all[(i + step + all.count) % all.count]
  }

  /// The open flow of this file.
  func document(of url: URL) -> FlowDocument? {
    documents.first { $0.file?.url.standardizedFileURL == url.standardizedFileURL }
  }

  public func open(_ url: URL) {
    if let open = document(of: url) {
      current = open
      shelf.put(url)
      return
    }
    let file: FlowFile
    do { file = try FlowFile(reading: url) } catch {
      problem = AppIssue(error, file: url)
      return
    }
    openTab(file.flow, file)
  }

  /// Asks first when there is something to lose.
  public func close(_ document: FlowDocument) {
    if document.isSaved {
      remove(document)
    } else {
      current = document
      closing = document
    }
  }

  public func remove(_ document: FlowDocument) {
    guard let i = documents.firstIndex(where: { $0 === document }) else { return }
    document.closeTest()
    document.stopPlay()
    documents.remove(at: i)
    if current === document {
      current = documents.isEmpty ? nil : documents[min(i, documents.count - 1)]
    }
    keep()
  }

  // MARK: Saving

  public enum Overwrite { case ask, always }

  /// Returns whether it is saved now. `place` asks for one if there is none.
  @discardableResult
  public func save(
    _ document: FlowDocument, _ overwrite: Overwrite = .ask, place: (FlowDocument) -> URL?
  ) -> Bool {
    _ = document.finishTyping()
    guard let file = document.file else {
      guard let url = place(document) else { return false }
      return save(document, as: url)
    }
    do { document.file = try file.save(document.flow, evenIfChanged: overwrite == .always) } catch {
      switch error {
      case .changed: changed = document
      case .failed(let text): problem = AppIssue(.saveFailed, text)
      }
      return false
    }
    keep()
    return true
  }

  /// Videos and models are found from the new place too, and the flow is called
  /// as the user has just called its file.
  @discardableResult
  public func save(_ document: FlowDocument, as url: URL) -> Bool {
    _ = document.finishTyping()
    if document.file != nil { document.movePaths(to: url.deletingLastPathComponent()) }
    document.takeName(of: url)
    do { document.file = try FlowFile.create(document.flow, at: url) } catch {
      if case .failed(let text) = error { problem = AppIssue(.saveFailed, text) }
      return false
    }
    document.look()
    shelf.put(url)
    keep()
    return true
  }

  /// What the other program wrote; can be undone.
  public func takeFromFile(_ document: FlowDocument) {
    guard let url = document.file?.url else { return }
    do {
      let file = try FlowFile(reading: url)
      document.file = file
      document.edit("Open Again") { $0 = file.flow }
    } catch {
      problem = AppIssue(error, file: url)
    }
  }

  /// The user comes back to the app: files may be new, changed or gone.
  public func lookAgain() {
    shelf.look()
    for document in documents {
      if document.isSaved, document.file?.isChangedOutside == true {
        takeFromFile(document)
      } else {
        document.look()
      }
    }
  }

  // MARK: After a crash

  /// Soon, not at each letter.
  private func keep() {
    keeping?.cancel()
    keeping = Task {
      try? await Task.sleep(for: .seconds(1))
      if !Task.isCancelled { keepNow() }
    }
  }

  public func keepNow() {
    keeping?.cancel()
    documents.forEach { $0.keepTrust() }
    let open = documents.filter { !$0.isUntouched }
    do {
      try drafts.save(
        open.map { Drafts.Draft(file: $0.file?.url, flow: $0.isSaved ? nil : $0.flow) })
    } catch {
      problem = AppIssue(.saveFailed, error.localizedDescription)
    }
  }
}

extension FlowDocument {
  /// The save panel offers the title, without "/".
  func takeName(of url: URL) {
    let name = Flow.title(of: url)
    guard flow.name != nil, title.replacing("/", with: "-") != name else { return }
    edit("Save As", key: "save as") { $0.name = name }
  }

  /// Files that are read, not those that the flow writes: these go next to it.
  func movePaths(to new: URL) {
    let old = folder
    guard old.standardizedFileURL != new.standardizedFileURL else { return }
    edit("Save As", key: "save as") { flow in
      for node in flow.nodes {
        for setting in catalog[node.type]?.settings ?? []
        where ["files", "model"].contains(setting.editor) {
          guard let value = node.settings[setting.key] else { continue }
          flow.set(setting.key, of: node.id, to: value.moved(from: old, to: new))
        }
      }
    }
  }
}
