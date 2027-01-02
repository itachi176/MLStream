import CoreGraphics
import FlowEngine

/// The way of each thing with an id through the images of a test.
struct Ways {
  private struct Key: Hashable {
    let name: String
    let number: Int
  }
  private struct Step {
    let image: Int
    let point: CGPoint
  }

  private var steps: [Key: [Step]] = [:]

  init(_ images: [[Row]]) {
    for (i, rows) in images.enumerated() {
      for row in rows {
        guard let number = row.number else { continue }
        steps[Key(name: row.name, number: number), default: []].append(
          Step(image: i, point: row.feet))
      }
    }
  }

  /// Where it was up to an image, in pixels of the video.
  func points(of row: Row, upTo image: Int) -> [CGPoint] {
    guard let number = row.number else { return [] }
    return (steps[Key(name: row.name, number: number)] ?? []).prefix { $0.image <= image }.map(
      \.point)
  }

  var isEmpty: Bool { steps.isEmpty }
}
