import CoreGraphics

/// Sizes that the file and the canvas share.
public enum CanvasGrid {
  public static let step: CGFloat = 8
  public static let node = CGSize(width: 184, height: 60)
  /// From one node to the next.
  public static let column: CGFloat = 256
  public static let row: CGFloat = 96

  public static func snap(_ p: CGPoint) -> CGPoint {
    CGPoint(x: (p.x / step).rounded() * step, y: (p.y / step).rounded() * step)
  }
}

extension Flow {
  /// The place, or the first one below it that is free.
  func freePlace(near place: CGPoint) -> CGPoint {
    var p = CanvasGrid.snap(place)
    let size = CanvasGrid.node
    while places.values.contains(where: {
      abs($0.x - p.x) < size.width + CanvasGrid.step && abs($0.y - p.y) < size.height + CanvasGrid.step
    }) {
      p.y += CanvasGrid.row
    }
    return p
  }
}
