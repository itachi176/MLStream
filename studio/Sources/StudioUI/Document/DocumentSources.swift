import FlowEngine
import FlowModel
import Foundation

/// A video or camera that comes to a node. Its place in the list is its number.
struct SourceVideo: Identifiable, Hashable {
  let id: Int
  let name: String
  let video: Video
}

extension FlowDocument {
  /// The videos that reach this node.
  func videos(before id: String) -> [SourceVideo] {
    flow.nodes.filter { $0.id != id && flow.leads(from: $0.id, to: id) }.flatMap(videos(of:))
  }

  func videos(of node: Node) -> [SourceVideo] {
    guard let type = catalog[node.type] else { return [] }
    for setting in type.settings where type.uses(setting, in: node) {
      let value = setting.value(in: node)
      switch setting.editor {
      case "files":
        return value.texts.enumerated().map { i, path in
          SourceVideo(id: i, name: (path as NSString).lastPathComponent, video: video(path))
        }
      case "cameras":
        return value.cameraList.enumerated().map { i, camera in
          SourceVideo(
            id: i, name: CameraAddress(camera.address)?.host ?? "Camera \(i + 1)",
            video: .camera(camera.address))
        }
      default: continue
      }
    }
    return []
  }

  /// Of a path in the flow.
  func video(_ path: String) -> Video {
    if path.contains("://"), let url = URL(string: path) { return .file(url) }
    return .file(FilePaths.full(path, in: folder))
  }
}

extension JSONValue {
  /// A text or a list of texts.
  var texts: [String] {
    arrayValue?.compactMap(\.stringValue) ?? [stringValue].compactMap(\.self).filter { !$0.isEmpty }
  }
}
