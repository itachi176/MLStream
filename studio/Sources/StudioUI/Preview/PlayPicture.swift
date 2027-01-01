import AppKit
import CoreVideo
import FlowEngine
import SwiftUI

/// Shows each picture as it comes. SwiftUI has no work with it, and nothing is
/// copied.
struct PlayPicture: NSViewRepresentable {
  let screen: PlayScreen

  func makeNSView(context: Context) -> PictureView {
    let view = PictureView()
    screen.attach { [weak view] in view?.show($0) }
    context.coordinator.screen = screen
    return view
  }

  func updateNSView(_ view: PictureView, context: Context) {}

  static func dismantleNSView(_ view: PictureView, coordinator: Coordinator) {
    coordinator.screen?.detach()
  }

  func makeCoordinator() -> Coordinator { Coordinator() }

  @MainActor final class Coordinator { var screen: PlayScreen? }

  final class PictureView: NSView {
    /// Held until the next one: the engine draws in the others.
    private var picture: PlayScreen.Picture?

    override init(frame: NSRect) {
      super.init(frame: frame)
      wantsLayer = true
      layerContentsRedrawPolicy = .never
      layer?.contentsGravity = .resizeAspect
      layer?.minificationFilter = .trilinear
    }

    required init?(coder: NSCoder) { nil }

    func show(_ new: PlayScreen.Picture?) {
      CATransaction.begin()
      CATransaction.setDisableActions(true)
      layer?.contents = new.flatMap { CVPixelBufferGetIOSurface($0.buffer)?.takeUnretainedValue() }
      CATransaction.commit()
      picture = new
    }
  }
}
