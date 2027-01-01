import CoreGraphics
import FlowEngine
import FlowModel

/// The columns of a table of things: the same for all images of a test, so that
/// nothing jumps while the slider moves.
struct RowTable {
  struct Column: Identifiable, Equatable {
    var id: String { key }
    let key: String
    /// The node has made it.
    let isNew: Bool
    let width: CGFloat
  }

  private static let first = ["name", "id", "score"]
  private static let last = ["x", "y", "width", "height"]

  let columns: [Column]

  init(_ results: [NodeResult], _ side: TestRun.Side) {
    var before: Set<String> = []
    var keys: [String] = []
    var seen: Set<String> = []
    var letters: [String: Int] = [:]
    var hasParent = false
    for result in results {
      for row in result.input { before.formUnion(row.json.keys) }
      for row in side == .input ? result.input : result.output {
        for key in row.json.keys where key != "box" && key != "parent" {
          if seen.insert(key).inserted { keys.append(key) }
          letters[key] = max(letters[key] ?? 0, Self.text(row, key).count)
        }
        hasParent = hasParent || row.json["parent"] != nil
      }
    }
    let middle = keys.filter { !Self.first.contains($0) }
    let all =
      Self.first.filter(seen.contains) + middle + (hasParent ? ["in"] : [])
      + (keys.isEmpty ? [] : Self.last)
    let hasInput = !before.isEmpty
    columns = all.map { key in
      let isNew =
        side == .output && hasInput && !before.contains(key) && !Self.last.contains(key)
        && key != "in"
      let wide = max(key.count + (isNew ? 6 : 0), letters[key] ?? (key == "in" ? 9 : 4))
      return Column(key: key, isNew: isNew, width: min(CGFloat(wide) * 8 + 20, 220))
    }
  }

  /// As the engine wrote it.
  static func text(_ row: Row, _ key: String) -> String {
    if key == "in" {
      guard let parent = row.json["parent"].flatMap(Row.init) else { return "" }
      return parent.title
    }
    let value = row.value(key)
    return value?.stringValue ?? value?.text ?? ""
  }
}

extension Row {
  /// "car 7"
  var title: String { number.map { "\(name) \($0)" } ?? name }
}
