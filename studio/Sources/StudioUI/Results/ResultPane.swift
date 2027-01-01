import FlowEngine
import FlowModel
import SwiftUI

/// Image, Table or JSON: for Input and Output of all nodes.
struct ResultFormat: View {
  @Bindable var test: TestRun

  var body: some View {
    Picker("Show results as", selection: $test.format) {
      ForEach(TestRun.Format.allCases, id: \.self) { Text($0.rawValue).tag($0) }
    }
    .pickerStyle(.segmented)
    .labelsHidden()
    .fixedSize()
    .disabled(test.images.isEmpty)
  }
}

/// Input or Output of a node in the shown image.
struct ResultPane: View {
  let document: FlowDocument
  let node: Node
  let side: TestRun.Side
  @State private var isLarge = false

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(spacing: 8) {
        Text(side == .input ? "Input" : "Output").font(.system(size: 13, weight: .semibold))
        Text(subtitle).font(.system(size: 12)).foregroundStyle(Look.ink2).lineLimit(1)
          .help(subtitle)
        Spacer(minLength: 0)
        if document.test.isOld, document.test.has(node.id) {
          Text("Old result").font(.system(size: 11, weight: .medium)).foregroundStyle(Look.orange)
            .fixedSize()
        }
        if side == .input, let before {
          Button("Node before", systemImage: "arrow.left") { document.choose(before) }
            .font(.system(size: 12, weight: .medium))
            .buttonStyle(QuietButtonStyle())
            .fixedSize()
        }
        if document.test.result(of: node.id) != nil {
          IconButton("Larger", symbol: "arrow.up.left.and.arrow.down.right") { isLarge = true }
        }
      }
      .frame(height: 20)
      if side == .output, let said = document.explanation(of: node.id) {
        ExplanationBox(document: document, said: said)
      }
      ResultBody(document: document, node: node, side: side)
    }
    .padding(.horizontal, 14)
    .padding(.vertical, 12)
    .frame(minWidth: 220, maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
    .sheet(isPresented: $isLarge) {
      LargeResult(document: document, id: node.id, side: side) { isLarge = false }
    }
    .accessibilityElement(children: .contain)
    .accessibilityLabel(side == .input ? "Input" : "Output")
  }

  private var before: String? { document.flow.wires(into: node.id).first?.from.node }

  private var subtitle: String { document.subtitle(of: node, side) }
}

extension FlowDocument {
  /// "from Zone", "7 boxes, count 10"
  func subtitle(of node: Node, _ side: TestRun.Side) -> String {
    let result = test.result(of: node.id)
    if side == .input {
      let names = flow.wires(into: node.id).map { title(of: $0.from.node) }
      let from = names.isEmpty ? "" : "from " + names.joined(separator: ", ")
      guard let result, !names.isEmpty else { return from }
      return from + ", \(result.input.count == 1 ? "1 box" : "\(result.input.count) boxes")"
    }
    guard let result, let type = catalog[node.type], !type.isOutput, type.group != "Source" else {
      return ""
    }
    if !result.ran { return "skipped this image" }
    var parts: [String] = []
    if let port = result.port { parts.append("went to “\(port)”") }
    parts.append(result.output.count == 1 ? "1 box" : "\(result.output.count) boxes")
    // about the image, those that this node makes
    let made = report.nodes[node.id]?.gives.filter(\.isOfImage) ?? []
    for (name, value) in result.values.pairs where made.contains(where: { $0.covers(name) }) {
      parts.append("\(name) \(value.stringValue ?? value.text)")
    }
    return parts.joined(separator: ", ")
  }
}

private struct ExplanationBox: View {
  let document: FlowDocument
  let said: Explanation

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 8) {
      Image(systemName: "questionmark.circle").foregroundStyle(Look.orange)
        .font(.system(size: 12, weight: .medium))
      VStack(alignment: .leading, spacing: 1) {
        Text(said.text).font(.system(size: 12, weight: .semibold))
        Text(said.help).font(.system(size: 11)).foregroundStyle(Look.ink2)
      }
      .fixedSize(horizontal: false, vertical: true)
      Spacer(minLength: 0)
    }
    .padding(.horizontal, 10)
    .padding(.vertical, 7)
    .background(Look.orange.opacity(0.07), in: .rect(cornerRadius: 8))
    .contentShape(.rect)
    .onTapGesture { document.choose(said.node, setting: said.setting) }
    .accessibilityElement(children: .combine)
  }
}
