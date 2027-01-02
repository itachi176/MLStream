import AppKit
import FlowEngine
import FlowModel
import SwiftUI

/// The JSON of the engine, to read and to copy.
struct ResultText: NSViewRepresentable {
  let text: String

  func makeNSView(context: Context) -> NSScrollView {
    let scroll = NSTextView.scrollableTextView()
    let view = scroll.documentView as! NSTextView
    view.isEditable = false
    view.isRichText = false
    view.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
    view.textColor = NSColor(Look.ink)
    view.backgroundColor = NSColor(Look.ground)
    view.textContainerInset = CGSize(width: 6, height: 8)
    view.setAccessibilityLabel("JSON")
    scroll.borderType = .noBorder
    scroll.wantsLayer = true
    scroll.layer?.cornerRadius = 8
    return scroll
  }

  func updateNSView(_ scroll: NSScrollView, context: Context) {
    guard let view = scroll.documentView as? NSTextView, view.string != text else { return }
    view.string = text
  }

  /// One line for each thing.
  static func text(_ result: NodeResult, _ side: TestRun.Side) -> String {
    let list = { (rows: [Row]) in
      rows.isEmpty
        ? "[]"
        : "[\n" + rows.map { "  " + JSONValue.object($0.json).text }.joined(separator: ",\n")
          + "\n]"
    }
    if side == .input { return list(result.input) }
    var parts = ["\"values\": " + JSONValue.object(result.values).text]
    if let port = result.port { parts.append("\"port\": " + JSONValue.string(port).text) }
    if !result.ran { parts.append("\"ran\": false") }
    parts.append("\"out\": " + list(result.output))
    return "{" + parts.joined(separator: ",\n ") + "}"
  }
}
