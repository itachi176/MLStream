import Foundation

/// The flows that were opened or saved on this Mac: only where their files are,
/// the last used first.
public struct Shelf: Sendable {
  private let url: URL

  public init(folder: URL) { url = folder.appending(path: "flows.json") }

  public func load() -> [URL] {
    guard let text = try? String(contentsOf: url, encoding: .utf8),
      let list = (try? JSONValue(parsing: text))?.arrayValue
    else { return [] }
    return list.compactMap { $0.stringValue.map { URL(filePath: $0) } }
  }

  public func save(_ files: [URL]) throws {
    let list = JSONValue.array(files.map { .string($0.path(percentEncoded: false)) })
    try FileManager.default.createDirectory(
      at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try Data(list.pretty().utf8).write(to: url, options: .atomic)
  }
}

/// A file on the shelf, as far as its card shows it.
public struct ShelfEntry: Sendable, Equatable, Identifiable {
  public enum State: Sendable { case fine, missing, unreadable }

  public let url: URL
  public let title: String
  /// Types of the nodes, in the order of the wires.
  public let types: [String]
  public let changed: Date?
  public let state: State

  public var id: URL { url }

  /// Before the file has been looked at.
  public init(_ url: URL) {
    self.init(url, title: Flow.title(of: url), types: [], changed: nil, state: .fine)
  }

  private init(_ url: URL, title: String, types: [String], changed: Date?, state: State) {
    self.url = url
    self.title = title
    self.types = types
    self.changed = changed
    self.state = state
  }

  public static func read(_ url: URL) -> ShelfEntry {
    let path = url.path(percentEncoded: false)
    let name = Flow.title(of: url)
    guard FileManager.default.fileExists(atPath: path) else {
      return ShelfEntry(url, title: name, types: [], changed: nil, state: .missing)
    }
    let facts = try? FileManager.default.attributesOfItem(atPath: path)
    let changed = facts?[.modificationDate] as? Date
    guard let flow = try? FlowFile(reading: url).flow else {
      return ShelfEntry(url, title: name, types: [], changed: changed, state: .unreadable)
    }
    return ShelfEntry(
      url, title: flow.title(in: url), types: flow.inOrder.compactMap { flow[$0]?.type },
      changed: changed, state: .fine)
  }
}

extension Flow {
  /// What a flow is called without a name of its own.
  public static func title(of url: URL?) -> String {
    url?.deletingPathExtension().lastPathComponent ?? "New flow"
  }

  public func title(in url: URL?) -> String {
    if let name, !name.isEmpty { name } else { Self.title(of: url) }
  }
}

extension FlowFile {
  /// "Gate copy.json" next to "Gate.json", with `flow` in it.
  public func duplicate(_ flow: Flow) throws(SaveProblem) -> FlowFile {
    let folder = url.deletingLastPathComponent()
    let name = Flow.title(of: url)
    var ending = " copy"
    var n = 2
    var place: URL { folder.appending(path: name + ending + ".json") }
    while FileManager.default.fileExists(atPath: place.path(percentEncoded: false)) {
      ending = " copy \(n)"
      n += 1
    }
    var copy = flow
    if copy.name?.isEmpty == false { copy.name = flow.title(in: url) + ending }
    return try Self.create(copy, at: place)
  }
}
