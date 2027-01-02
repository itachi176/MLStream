import Foundation

/// What is open, also what is not saved yet: it is there again after a crash.
public struct Drafts: Sendable {
  public struct Draft: Sendable, Equatable {
    public var file: URL?
    /// nil: as in the file
    public var flow: Flow?

    public init(file: URL?, flow: Flow?) {
      self.file = file
      self.flow = flow
    }
  }

  public let folder: URL
  private var url: URL { folder.appending(path: "open.json") }

  public init(folder: URL) { self.folder = folder }

  public static var standard: Drafts {
    Drafts(
      folder: URL.applicationSupportDirectory.appending(path: "MLStream Studio"))
  }

  public func load() -> [Draft] {
    guard let text = try? String(contentsOf: url, encoding: .utf8),
      let list = (try? JSONValue(parsing: text))?.arrayValue
    else { return [] }
    return list.compactMap {
      let o = $0.objectValue
      let file = o?["file"]?.stringValue.map { URL(filePath: $0) }
      let flow = o?["flow"].flatMap { try? Flow(text: $0.text) }
      return file == nil && flow == nil ? nil : Draft(file: file, flow: flow)
    }
  }

  public func save(_ drafts: [Draft]) throws {
    let list = JSONValue.array(
      drafts.map {
        var o = JSONObject()
        o["file"] = ($0.file?.path(percentEncoded: false)).map(JSONValue.string)
        o["flow"] = $0.flow?.json
        return .object(o)
      })
    try FileManager.default.createDirectory(
      at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try Data(list.text.utf8).write(to: url, options: .atomic)
  }
}
