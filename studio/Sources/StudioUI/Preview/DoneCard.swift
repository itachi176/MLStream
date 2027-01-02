import FlowEngine
import FlowModel
import SwiftUI

/// What Save and Send have just done.
struct DoneCard: View {
  let document: FlowDocument

  var body: some View {
    PreviewCard(title: "Saved and sent") {
      ForEach(document.outputNodes) { node in
        let done = document.play.done[node.id]
        VStack(alignment: .leading, spacing: 5) {
          HStack(spacing: 8) {
            Image(systemName: NodeLook.of(document.catalog[node.type]).symbol)
              .foregroundStyle(Look.ink2)
              .frame(width: 18)
            Text(place(node, done)).lineLimit(1).truncationMode(.middle)
            Spacer(minLength: 8)
            Text(done.map { "\($0.count)" } ?? "0").fontWeight(.semibold).monospacedDigit()
              .accessibilityLabel("\(done?.count ?? 0) results")
            if let file = done?.file {
              IconButton("Show in Finder", symbol: "folder") { FilePanels.show(file) }
            }
          }
          .font(.system(size: 13))
          .frame(minHeight: 28)
          ForEach(Array((done?.rows ?? []).suffix(3).reversed().enumerated()), id: \.offset) {
            _, row in
            Text(DoneRow.say(row))
              .font(.system(size: 12)).monospacedDigit()
              .foregroundStyle(Look.ink2)
              .lineLimit(1)
              .padding(.leading, 26)
          }
        }
      }
    }
  }

  private func place(_ node: Node, _ done: PlayDone?) -> String {
    if let file = done?.file { return file.lastPathComponent }
    if let address = done?.address { return address }
    let text = document.catalog[node.type]?.summary(of: node) ?? node.type
    return text.contains("://") ? text : (text as NSString).lastPathComponent
  }
}

/// A result on one line: its time, what it is, and the first values.
enum DoneRow {
  private static let known: Set<String> = [
    "time", "video_time", "source", "image", "name", "id", "box", "score", "parent", "picture",
    "pictures", "cut",
  ]

  static func say(_ row: JSONObject) -> String {
    var words: [String] = []
    if let second = row["video_time"]?.doubleValue { words.append("\(second.plain(1)) s") }
    if let thing = Row(.object(row)), !thing.name.isEmpty { words.append(thing.title) }
    for (key, value) in row.pairs where !known.contains(key) && !key.hasSuffix(" score") {
      switch value {
      case .string(let text) where !text.isEmpty: words.append(text)
      case .number(let number): words.append("\(key) \(number.value.short)")
      default: continue
      }
      if words.count == 5 { break }
    }
    return words.joined(separator: " · ")
  }
}
