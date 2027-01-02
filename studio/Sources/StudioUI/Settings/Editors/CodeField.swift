import AppKit
import SwiftUI

/// Code with numbers of the lines. The line of an error is red.
struct CodeField: NSViewRepresentable {
  let text: String
  let wrongLine: Int?
  let change: (String) -> Void

  func makeCoordinator() -> Coordinator { Coordinator() }

  func makeNSView(context: Context) -> NSScrollView {
    let scroll = NSTextView.scrollableTextView()
    let view = scroll.documentView as! NSTextView
    view.delegate = context.coordinator
    view.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
    view.textColor = NSColor(Look.ink)
    view.isRichText = false
    // the flow has its own undo, for all of it
    view.allowsUndo = false
    view.isAutomaticQuoteSubstitutionEnabled = false
    view.isAutomaticDashSubstitutionEnabled = false
    view.isAutomaticTextReplacementEnabled = false
    view.isAutomaticSpellingCorrectionEnabled = false
    view.textContainerInset = CGSize(width: 4, height: 8)
    view.backgroundColor = NSColor(Look.ground)
    view.setAccessibilityLabel("Code")
    scroll.borderType = .noBorder
    scroll.hasVerticalRuler = true
    scroll.verticalRulerView = LineNumbers(view, in: scroll)
    scroll.rulersVisible = true
    return scroll
  }

  func updateNSView(_ scroll: NSScrollView, context: Context) {
    context.coordinator.change = change
    guard let view = scroll.documentView as? NSTextView else { return }
    if view.string != text {
      let place = view.selectedRange()
      view.string = text
      view.setSelectedRange(
        NSRange(location: min(place.location, (text as NSString).length), length: 0))
    }
    let numbers = scroll.verticalRulerView as? LineNumbers
    numbers?.wrongLine = wrongLine
    numbers?.needsDisplay = true
  }

  @MainActor
  final class Coordinator: NSObject, NSTextViewDelegate {
    var change: (String) -> Void = { _ in }

    func textDidChange(_ notification: Notification) {
      if let view = notification.object as? NSTextView { change(view.string) }
    }

    /// Spaces as Python likes them.
    func textView(_ view: NSTextView, doCommandBy command: Selector) -> Bool {
      switch command {
      case #selector(NSResponder.insertTab(_:)):
        view.insertText("    ", replacementRange: view.selectedRange())
      case #selector(NSResponder.insertNewline(_:)):
        view.insertText(
          "\n" + Self.indent(of: view.string, at: view.selectedRange().location),
          replacementRange: view.selectedRange())
      default: return false
      }
      return true
    }

    /// As far in as the line above, and one more after a colon.
    static func indent(of text: String, at place: Int) -> String {
      let before = (text as NSString).substring(to: place)
      let line = before.split(separator: "\n", omittingEmptySubsequences: false).last ?? ""
      let isBlock = line.trimmingCharacters(in: .whitespaces).hasSuffix(":")
      return line.prefix { $0 == " " } + (isBlock ? "    " : "")
    }
  }

  /// "line 3: NameError: ..."
  static func line(in text: String) -> Int? {
    text.firstMatch(of: /\bline (\d+)/).flatMap { Int($0.1) }
  }
}

private final class LineNumbers: NSRulerView {
  var wrongLine: Int?

  init(_ view: NSTextView, in scroll: NSScrollView) {
    super.init(scrollView: scroll, orientation: .verticalRuler)
    clientView = view
    ruleThickness = 34
    clipsToBounds = true
  }

  required init(coder: NSCoder) { fatalError("not from a file") }

  override func draw(_ dirty: NSRect) { drawHashMarksAndLabels(in: dirty) }

  override func drawHashMarksAndLabels(in rect: NSRect) {
    NSColor(Look.ground).setFill()
    bounds.fill()
    guard let view = clientView as? NSTextView, let layout = view.layoutManager else { return }
    let text = view.string as NSString
    let top = convert(NSPoint.zero, from: view).y + view.textContainerInset.height
    var (number, start) = (1, 0)
    while start <= text.length {
      let line = text.lineRange(for: NSRange(location: start, length: 0))
      let box =
        start < text.length
        ? layout.lineFragmentRect(
          forGlyphAt: layout.glyphIndexForCharacter(at: start), effectiveRange: nil)
        : layout.extraLineFragmentRect
      if start == text.length && box.height == 0 { break }
      let isWrong = number == wrongLine
      let said = NSAttributedString(
        string: String(number),
        attributes: [
          .font: NSFont.monospacedDigitSystemFont(ofSize: 11, weight: isWrong ? .bold : .regular),
          .foregroundColor: NSColor(isWrong ? Look.red : Look.ink2.opacity(0.7)),
        ])
      let size = said.size()
      said.draw(
        at: NSPoint(
          x: ruleThickness - 8 - size.width, y: top + box.minY + (box.height - size.height) / 2))
      number += 1
      if line.upperBound == start { break }
      start = line.upperBound
    }
  }
}
