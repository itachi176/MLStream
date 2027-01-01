import FlowEngine
import FlowModel
import SwiftUI

/// What a node got or made, or why there is nothing to see.
struct ResultBody: View {
  let document: FlowDocument
  let node: Node
  let side: TestRun.Side
  /// nil: as chosen for all.
  var format: TestRun.Format?
  var isLarge = false

  private var test: TestRun { document.test }
  private var type: NodeType? { document.catalog[node.type] }

  var body: some View {
    Group {
      if let result = test.result(of: node.id), why == nil {
        switch format ?? test.format {
        case .image: image(result)
        case .table: table(result)
        case .json: ResultText(text: ResultText.text(result, side))
        }
      } else {
        Text(why ?? "")
          .font(.system(size: 12))
          .foregroundStyle(Look.ink2)
          .multilineTextAlignment(.center)
          .padding(12)
          .frame(maxWidth: .infinity, maxHeight: .infinity)
          .background(Look.ground, in: .rect(cornerRadius: 10))
      }
    }
    .opacity(test.isOld ? 0.5 : 1)
  }

  private var why: String? {
    if side == .input, type?.group == "Source" { return "The flow begins here." }
    if side == .output, type?.isOutput == true {
      return "The flow ends here. A test saves nothing and sends nothing."
    }
    if test.images.isEmpty {
      return test.isRunning ? "Testing" : "Test will show images and results here."
    }
    if !test.has(node.id) {
      guard let problem = test.left, test.tested?[node.id] != nil else {
        return "Not tested yet."
      }
      let place = problem.node.map { document.title(of: $0) } ?? "the flow"
      return "Not tested: there is something to fix in \(place)."
    }
    return test.result(of: node.id) == nil ? "Nothing came here in this image." : nil
  }

  private func choose(_ row: Row?) { test.chosen = row }

  // MARK: Table

  @ViewBuilder private func table(_ result: NodeResult) -> some View {
    let rows = side == .input ? result.input : result.output
    if rows.isEmpty {
      Text("No boxes in this image.")
        .font(.system(size: 12)).foregroundStyle(Look.ink2)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Look.ground, in: .rect(cornerRadius: 10))
    } else {
      ResultTable(
        table: test.table(of: node.id, side), rows: rows, chosen: test.chosen, choose: choose)
    }
  }

  // MARK: Image

  @ViewBuilder private func image(_ result: NodeResult) -> some View {
    let shown = test.picture
    if side == .output, !result.cuts.isEmpty {
      ResultPieces(
        picture: shown?.picture.image, size: test.size, pieces: result.cuts,
        rows: result.cuts.count == result.input.count ? result.input : [], chosen: test.chosen,
        choose: choose, height: isLarge ? 150 : 76)
    } else {
      ResultPicture(scene: scene(result, shown?.picture), choose: choose)
        .overlay(alignment: .bottomLeading) {
          if let note = note(shown?.before) {
            Text(note)
              .font(.system(size: 11, weight: .medium)).foregroundStyle(.white)
              .padding(.horizontal, 8).padding(.vertical, 3)
              .background(.black.opacity(0.6), in: .capsule)
              .padding(6)
          }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
    }
  }

  private func note(_ before: Double?) -> String? {
    guard let before else { return "No picture kept. Test again to see it." }
    return before > 0.001
      ? "Picture from \(before.plain(2)) s before" : nil
  }

  private func scene(_ result: NodeResult, _ picture: VideoPicture?) -> ResultPicture.Scene {
    let rows = side == .input ? result.input : result.output
    let ways = test.ways(of: node.id)
    return ResultPicture.Scene(
      picture: picture?.image, size: test.size, rows: rows, chosen: test.chosen,
      ways: ways.isEmpty
        ? [] : rows.map { ways.points(of: $0, upTo: test.current) }.filter { !$0.isEmpty },
      marks: marks, words: words(rows))
  }

  /// Its name, and what this node has found out about it.
  private func words(_ rows: [Row]) -> [String] {
    let new =
      side == .input
      ? []
      : test.table(of: node.id, .output).columns.filter(\.isNew).map(\.key).filter { $0 != "id" }
    return rows.map { row in
      ([row.title] + new.compactMap { row.json[$0]?.stringValue }).joined(separator: " ")
    }
  }

  /// Lines and areas up to here, and the box of a Crop.
  private var marks: [ResultPicture.Mark] {
    guard let flow = test.ran else { return [] }
    return flow.nodes.flatMap { other -> [ResultPicture.Mark] in
      guard !other.isOff, other.id == node.id || flow.leads(from: other.id, to: node.id),
        let type = document.catalog[other.type]
      else { return [] }
      return type.settings.compactMap { setting in
        let kinds: [String: PlaceShape.Kind] = ["line": .line, "area": .area, "box": .box]
        guard let kind = setting.editor.flatMap({ kinds[$0] }), type.uses(setting, in: other),
          kind != .box || other.id == node.id,
          let points = Places(setting.value(in: other))?.points(of: test.source)
        else { return nil }
        return ResultPicture.Mark(kind: kind, points: points)
      }
    }
  }
}
