import AppKit
import SwiftUI

/// Two fingers move the canvas, a pinch or the wheel with Cmd zooms it.
/// SwiftUI has no gesture for this.
struct ScrollCatcher: NSViewRepresentable {
  let scroll: (CGSize) -> Void
  let zoom: (CGFloat, CGPoint) -> Void

  func makeNSView(context: Context) -> CatcherView { CatcherView() }

  func updateNSView(_ view: CatcherView, context: Context) {
    view.scroll = scroll
    view.zoom = zoom
  }

  static func dismantleNSView(_ view: CatcherView, coordinator: ()) { view.stop() }

  final class CatcherView: NSView {
    var scroll: (CGSize) -> Void = { _ in }
    var zoom: (CGFloat, CGPoint) -> Void = { _, _ in }
    private var monitor: Any?

    override var isFlipped: Bool { true }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewDidMoveToWindow() {
      stop()
      guard window != nil else { return }
      monitor = NSEvent.addLocalMonitorForEvents(matching: [.scrollWheel, .magnify]) {
        [weak self] event in
        self?.take(event) == true ? nil : event
      }
    }

    func stop() {
      if let monitor { NSEvent.removeMonitor(monitor) }
      monitor = nil
    }

    /// Lists above the canvas scroll themselves.
    private func take(_ event: NSEvent) -> Bool {
      guard event.window === window, let window else { return false }
      let point = convert(event.locationInWindow, from: nil)
      guard bounds.contains(point) else { return false }
      var hit = window.contentView?.superview?.hitTest(event.locationInWindow)
      while let view = hit {
        if view is NSScrollView { return false }
        hit = view.superview
      }
      if event.type == .magnify {
        zoom(1 + event.magnification, point)
      } else if event.modifierFlags.contains(.command) {
        zoom(exp(event.scrollingDeltaY * (event.hasPreciseScrollingDeltas ? 0.01 : 0.1)), point)
      } else {
        let k: CGFloat = event.hasPreciseScrollingDeltas ? 1 : 12
        scroll(CGSize(width: event.scrollingDeltaX * k, height: event.scrollingDeltaY * k))
      }
      return true
    }
  }
}
