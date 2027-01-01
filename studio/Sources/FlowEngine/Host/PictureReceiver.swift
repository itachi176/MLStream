import CMLFlow
import CoreVideo
import Foundation
import VideoToolbox

/// Pictures that come from mlstream-host.
final class PictureReceiver: Sendable {
  struct Picture: @unchecked Sendable {
    let about: MLPictureAbout
    let buffer: CVPixelBuffer

    /// A copy: the other process can use its memory again.
    var image: CGImage? {
      var image: CGImage?
      VTCreateCGImageFromCVPixelBuffer(buffer, options: nil, imageOut: &image)
      return image
    }
  }

  private final class Box: Sendable {
    let take: @Sendable (Picture) -> Void
    init(_ take: @escaping @Sendable (Picture) -> Void) { self.take = take }
  }

  nonisolated(unsafe) private let port: OpaquePointer
  private let box: Box
  let name: String

  /// `take` runs on a thread of the port.
  init(_ take: @escaping @Sendable (Picture) -> Void) throws(HostProblem) {
    box = Box(take)
    var error: UnsafeMutablePointer<GError>?
    let port = ml_picture_port_listen(
      { about, picture, data in
        guard let about, let picture, let data else { return }
        Unmanaged<Box>.fromOpaque(data).takeUnretainedValue()
          .take(Picture(about: about.pointee, buffer: picture))
      }, Unmanaged.passUnretained(box).toOpaque(), &error)
    guard let port else {
      let text = error.map { String(cString: $0.pointee.message) } ?? ""
      g_clear_error(&error)
      throw .missing(text)
    }
    self.port = port
    name = String(cString: ml_picture_port_get_name(port))
  }

  deinit { ml_picture_port_free(port) }
}
