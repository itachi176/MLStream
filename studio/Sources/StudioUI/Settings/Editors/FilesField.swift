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
        HStack(spacing: 10) {
          VideoLine(stills: document.stills, video: document.video(path), path: path)
          Spacer(minLength: 0)
          IconButton("Remove", symbol: "xmark") {
            var new = paths
            new.remove(at: i)
            set(new)
          }
        }
        .padding(.leading, 5)
        .padding(.trailing, 4)
        .frame(height: 44)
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

/// What is in the video: a small picture, its name and how long it is.
private struct VideoLine: View {
  let stills: Stills
  let video: Video
  let path: String

  var body: some View {
    let small = stills.thumbnail(video)
    HStack(spacing: 10) {
      Group {
        if let small {
          Image(decorative: small.image, scale: 1).resizable().scaledToFill()
        } else {
          Image(systemName: "film").foregroundStyle(Look.ink2)
        }
      }
      .frame(width: 60, height: 34)
      .background(Look.soft)
      .clipShape(.rect(cornerRadius: 5))
      VStack(alignment: .leading, spacing: 1) {
        Text((path as NSString).lastPathComponent)
          .font(.system(size: 13)).lineLimit(1).truncationMode(.middle)
        if let said {
          Text(said).font(.system(size: 11)).foregroundStyle(isBad ? Look.red : Look.ink2)
            .lineLimit(1)
        }
      }
    }
    .help(path)
    .task(id: video) { if stills.thumbnail(video) == nil { await stills.load(video) } }
  }

  private var isBad: Bool {
    if case .failed = stills[video, 0] { true } else { false }
  }

  private var said: String? {
    if case .failed(let title, _) = stills[video, 0] { return title }
    guard let length = stills.thumbnail(video)?.length else { return nil }
    return Duration.seconds(length.rounded()).formatted(
      .time(pattern: length < 3600 ? .minuteSecond : .hourMinuteSecond))
  }
}
