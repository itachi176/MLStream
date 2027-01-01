import FlowEngine
import FlowModel
import SwiftUI

/// Videos: choose them, or drop them here from the Finder.
struct FilesField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array(paths.enumerated()), id: \.offset) { i, path in
        HStack(spacing: 8) {
          Image(systemName: "film").foregroundStyle(Look.ink2)
          Text((path as NSString).lastPathComponent).lineLimit(1).help(path)
          Spacer()
          IconButton("Remove", symbol: "xmark") {
            var new = paths
            new.remove(at: i)
            set(new)
          }
        }
        .font(.system(size: 13))
        .padding(.leading, 10)
        .frame(height: 32)
        .background(Look.ground, in: .rect(cornerRadius: 8))
      }
      Button(paths.isEmpty ? "Choose videos" : "Add more") {
        add(FilePanels.chooseFiles(kind: .video, in: document.folder))
      }
      .buttonStyle(SmallButtonStyle())
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .dropDestination(for: URL.self) { urls, _ in
      add(urls)
      return !urls.isEmpty
    }
  }

  private var paths: [String] {
    setting.value(in: node).arrayValue?.compactMap(\.stringValue) ?? []
  }

  private func add(_ urls: [URL]) {
    set(paths + urls.map { FilePaths.short($0, from: document.folder) })
  }

  private func set(_ paths: [String]) {
    document.endTyping()
    document.set(setting, of: node.id, to: .array(paths.map(JSONValue.string)))
  }
}
