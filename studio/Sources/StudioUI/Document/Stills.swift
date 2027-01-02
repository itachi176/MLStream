import CoreGraphics
import FlowEngine
import Foundation
import Observation

/// Pictures of videos and cameras that were asked for.
@MainActor @Observable
final class Stills {
  enum State {
    case loading
    case ready(Still)
    case failed(title: String, detail: String)
  }

  private struct Key: Hashable {
    let video: Video
    let second: Int
  }

  @ObservationIgnored private let engine: any Engine
  @ObservationIgnored private let catalog: Catalog
  private var states: [Key: State] = [:]
  private var small: [Video: Small] = [:]
  /// Big pictures, oldest first.
  @ObservationIgnored private var order: [Key] = []
  private static let most = 12

  struct Small {
    let image: CGImage
    let length: Double?
  }

  init(engine: any Engine, catalog: Catalog) {
    self.engine = engine
    self.catalog = catalog
  }

  subscript(video: Video, second: Double) -> State? {
    states[Key(video: video, second: Int(second))]
  }

  /// For a row in a list; stays when the big one is gone.
  func thumbnail(_ video: Video) -> Small? { small[video] }

  /// Asks for it, unless it is there. One that failed is tried again.
  func load(_ video: Video, at second: Double = 0, again: Bool = false) async {
    let key = Key(video: video, second: Int(second))
    switch states[key] {
    case .loading: return
    case .ready where !again: return
    default: break
    }
    states[key] = .loading
    do throws(StillProblem) {
      let still = try await engine.still(of: video, at: Double(key.second))
      states[key] = .ready(still)
      small[video] = small[video] ?? Self.shrink(still)
      keep(key)
    } catch {
      states[key] = say(error)
    }
  }

  private func keep(_ key: Key) {
    order.removeAll { $0 == key }
    order.append(key)
    if order.count > Self.most { states[order.removeFirst()] = nil }
  }

  private func say(_ problem: StillProblem) -> State {
    switch problem {
    case .issue(let issue):
      let kind = catalog.issues[issue.code]
      return .failed(title: kind?.title ?? issue.sentence, detail: kind?.help ?? issue.text)
    case .host(let problem):
      let issue = AppIssue(problem)
      return .failed(title: issue.title, detail: issue.help)
    }
  }

  private static func shrink(_ still: Still) -> Small? {
    let height = 72
    let width = max(Int(still.size.width / max(still.size.height, 1) * CGFloat(height)), 1)
    guard
      let context = CGContext(
        data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)
    else { return nil }
    context.interpolationQuality = .medium
    context.draw(still.image, in: CGRect(x: 0, y: 0, width: width, height: height))
    return context.makeImage().map { Small(image: $0, length: still.length) }
  }
}
