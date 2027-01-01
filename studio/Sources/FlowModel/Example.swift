import Foundation

/// A sample flow: a file like any other, with a guide in it.
public struct Example: Sendable, Equatable, Identifiable {
  /// The name of the file, which also gives the order.
  public let id: String
  public let flow: Flow

  public init(id: String, flow: Flow) {
    self.id = id
    self.flow = flow
  }

  public var title: String { flow.name ?? id }
  public var say: String { flow.guide?.say ?? "" }

  /// All in this folder. One that cannot be read is left out.
  public static func all(in folder: URL?) -> [Example] {
    guard let folder,
      let files = try? FileManager.default.contentsOfDirectory(
        at: folder, includingPropertiesForKeys: nil)
    else { return [] }
    return files.filter { $0.pathExtension == "json" }
      .sorted { $0.lastPathComponent < $1.lastPathComponent }
      .compactMap { url in
        (try? FlowFile(reading: url)).map {
          Example(id: url.deletingPathExtension().lastPathComponent, flow: $0.flow)
        }
      }
  }
}
