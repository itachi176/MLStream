import Foundation

/// Paths in a flow begin in the folder of its file.
public enum FilePaths {
  /// Short for what lies below the folder, else the whole path.
  public static func short(_ url: URL, from folder: URL) -> String {
    let path = url.standardizedFileURL.path(percentEncoded: false)
    var start = folder.standardizedFileURL.path(percentEncoded: false)
    if !start.hasSuffix("/") { start += "/" }
    return path.hasPrefix(start) ? String(path.dropFirst(start.count)) : path
  }

  public static func full(_ path: String, in folder: URL) -> URL {
    URL(filePath: path, relativeTo: folder).standardizedFileURL
  }
}

extension JSONValue {
  /// The same files seen from another folder. What is not a file there stays.
  public func moved(from old: URL, to new: URL) -> JSONValue {
    switch self {
    case .string(let path) where !path.isEmpty && !path.hasPrefix("/") && !path.contains("://"):
      let url = FilePaths.full(path, in: old)
      let isThere = FileManager.default.fileExists(atPath: url.path(percentEncoded: false))
      return isThere ? .string(FilePaths.short(url, from: new)) : self
    case .array(let a): return .array(a.map { $0.moved(from: old, to: new) })
    default: return self
    }
  }
}

public enum Folders {
  public static func make(_ path: String) throws {
    try FileManager.default.createDirectory(
      atPath: path, withIntermediateDirectories: true)
  }
}
