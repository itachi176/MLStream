import FlowEngine
import Foundation
import Testing

/// Pictures from the real mlstream-host.
@Suite(.serialized) struct StillTests {
  private let engine = LiveEngine()

  /// Two seconds, 320 x 240.
  private func clip() throws -> URL {
    let url = URL.temporaryDirectory.appending(path: "studio \(UUID().uuidString).mp4")
    let process = Process()
    process.executableURL = URL(filePath: "/opt/homebrew/bin/gst-launch-1.0")
    process.arguments = [
      "-q", "videotestsrc", "num-buffers=60", "!",
      "video/x-raw,width=320,height=240,framerate=30/1",
      "!", "vtenc_h264", "!", "h264parse", "!", "mp4mux", "!", "filesink",
      "location=\(url.path(percentEncoded: false))",
    ]
    process.standardOutput = FileHandle.nullDevice
    process.standardError = FileHandle.nullDevice
    try process.run()
    process.waitUntilExit()
    return url
  }

  @Test(.timeLimit(.minutes(1))) func ofAVideo() async throws {
    let url = try clip()
    let still = try await engine.still(of: .file(url), at: 1)
    #expect(still.size == CGSize(width: 320, height: 240))
    #expect(abs((still.length ?? 0) - 2) < 0.1)
    #expect(still.image.width > 0)
    // longer than the video: the beginning
    #expect(try await engine.still(of: .file(url), at: 60).size == still.size)
    // many at once come one after the other
    try await withThrowingTaskGroup(of: CGSize.self) { group in
      for i in 0..<6 {
        group.addTask { try await engine.still(of: .file(url), at: Double(i) / 4).size }
      }
      for try await size in group { #expect(size == still.size) }
    }
  }

  @Test(.timeLimit(.minutes(1))) func saysWhatIsWrong() async throws {
    let text = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString).mp4")
    try "no video".write(to: text, atomically: true, encoding: .utf8)
    for (video, code) in [
      (Video.file(text), "video-unreadable"),
      (.file(URL(filePath: "/no/such.mp4")), "file-missing"),
      (.camera("rtsp://127.0.0.1:1/x"), "camera-offline"),
    ] {
      do {
        _ = try await engine.still(of: video, at: 0)
        Issue.record("no error for \(video)")
      } catch {
        guard case .issue(let issue) = error else {
          Issue.record("\(error)")
          continue
        }
        #expect(issue.code == code)
      }
    }
    // and it still works
    #expect(try await engine.still(of: .file(try clip()), at: 0).size.width == 320)
  }
}
