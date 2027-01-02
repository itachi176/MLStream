import CoreVideo
import Dispatch
import IOSurface
import Synchronization
import VideoToolbox

/// The newest picture of a running flow. Older ones that nobody had time to
/// show are gone.
public final class PlayScreen: Sendable {
  /// Nothing is copied: the other process does not draw over it as long as
  /// somebody holds it.
  public struct Picture: @unchecked Sendable {
    public let buffer: CVPixelBuffer
    public var width: Int { CVPixelBufferGetWidth(buffer) }
    public var height: Int { CVPixelBufferGetHeight(buffer) }

    /// A copy, to keep it.
    public var image: CGImage? {
      var image: CGImage?
      VTCreateCGImageFromCVPixelBuffer(buffer, options: nil, imageOut: &image)
      return image
    }
  }

  private struct State {
    var newest: Picture?
    var isComing = false
    var count = 0
  }

  private let state = Mutex(State())
  @MainActor private var show: ((Picture?) -> Void)?

  public init() {}

  /// How many have come.
  public var count: Int { state.withLock { $0.count } }

  public var hasPicture: Bool { state.withLock { $0.newest != nil } }

  /// `show` is called on the main thread, at once if there is a picture.
  @MainActor public func attach(_ show: @escaping (Picture?) -> Void) {
    self.show = show
    show(state.withLock { $0.newest })
  }

  @MainActor public func detach() { show = nil }

  public func clear() { take(nil) }

  /// From any thread.
  func take(_ buffer: CVPixelBuffer) { take(Picture(buffer: buffer)) }

  private func take(_ picture: Picture?) {
    let isFirst = state.withLock { state in
      state.newest = picture
      if picture != nil { state.count += 1 }
      defer { state.isComing = true }
      return !state.isComing
    }
    guard isFirst else { return }
    DispatchQueue.main.async {
      let newest = self.state.withLock { state in
        state.isComing = false
        return state.newest
      }
      MainActor.assumeIsolated { self.show?(newest) }
    }
  }
}
