import AppKit
import SwiftUI

/// How boxes and their labels look: as the engine draws them on a video
/// (plugins/mlstream/mlosdlook.c). Keep the colours the same there.
struct BoxLook {
  private static let colors = [
    0xF472B6, 0x22E3FF, 0x34E0A1, 0x7DD3FC, 0xFFD08A, 0xFF8FAB, 0xC6F24E, 0x2DD4BF,
    0xE879F9, 0x93C5FD, 0xFDE047, 0x86EFAC, 0xFDA4AF, 0xA5F3FC, 0xFF7A8A, 0x4DB5FF,
  ].map { NSColor(Color(hex: $0)) }

  static let chosen = NSColor(Color(hex: 0xFF8A3D))
  static let shape = NSColor(Color(hex: 0x8F75FF))

  /// One per name, the same in every picture.
  static func color(of name: String) -> NSColor { colors[colorIndex(of: name)] }

  static func colorIndex(of name: String) -> Int {
    var h: UInt32 = 108
    for byte in name.utf8 { h = (h ^ UInt32(byte)) &* 16_777_619 }
    return Int((h ^ (h >> 15)) % UInt32(colors.count))
  }

  /// Of the text, in points.
  let size: CGFloat
  /// Of a fine line.
  let line: CGFloat

  /// For a picture that is shown this wide: lines and text do not hide it when
  /// it is small.
  init(width: CGFloat) {
    size = (width / 80).clamped(to: 9...12)
    line = width < 600 ? 0.75 : 1
  }

  // MARK: Lines

  /// A fine outline with strong corners, inside `rect`.
  func box(_ rect: CGRect, color: NSColor, isChosen: Bool = false) {
    let side = min(rect.width, rect.height)
    guard side > 0 else { return }
    let strong = max(line, min(line * (isChosen ? 3 : 2), side / 12))
    let fine = isChosen ? max(line, strong / 2) : line
    stroke(NSBezierPath(rect: rect.insetBy(dx: -line / 2, dy: -line / 2)), line, Self.shade)
    stroke(NSBezierPath(rect: rect.insetBy(dx: fine / 2, dy: fine / 2)), fine, color)
    guard strong > fine else { return }
    let (r, length) = (rect.insetBy(dx: strong / 2, dy: strong / 2), min(side * 0.25, size * 1.5))
    let path = NSBezierPath()
    for (x, dx) in [(r.minX, length), (r.maxX, -length)] {
      for (y, dy) in [(r.minY, length), (r.maxY, -length)] {
        path.move(to: CGPoint(x: x, y: y + dy))
        path.line(to: CGPoint(x: x, y: y))
        path.line(to: CGPoint(x: x + dx, y: y))
      }
    }
    stroke(path, strong, color)
  }

  /// Where something has been: older parts are fainter.
  func way(_ points: [CGPoint], color: NSColor) {
    guard let last = points.last else { return }
    for (i, (a, b)) in zip(points, points.dropFirst()).enumerated() {
      let path = NSBezierPath()
      path.move(to: a)
      path.line(to: b)
      path.lineCapStyle = .round
      let age = CGFloat(i + 1) / CGFloat(points.count - 1)
      stroke(path, line * 1.5, color.withAlphaComponent(0.15 + 0.85 * age))
    }
    dot(last, color: color)
  }

  /// A line or an area of the flow; a line has an arrow to the side that is
  /// "in": the right one, seen from its first point.
  func shape(_ points: [CGPoint], isLine: Bool) {
    guard let first = points.first else { return }
    let path = NSBezierPath()
    path.move(to: first)
    points.dropFirst().forEach { path.line(to: $0) }
    path.lineJoinStyle = .round
    if !isLine {
      path.close()
      Self.shape.withAlphaComponent(0.14).setFill()
      path.fill()
    }
    stroke(path, line * 1.5 + 2, Self.shade)
    stroke(path, line * 1.5, Self.shape)
    if isLine, points.count == 2 { arrow(points[0], points[1]) }
    points.forEach { dot($0, color: Self.shape) }
  }

  private func arrow(_ a: CGPoint, _ b: CGPoint) {
    let length = max(hypot(b.x - a.x, b.y - a.y), 1)
    let (x, y) = ((b.x - a.x) / length, (b.y - a.y) / length)
    let middle = CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
    let (l, half) = (size, size * 0.55)
    let path = NSBezierPath()
    path.move(to: CGPoint(x: middle.x - y * l, y: middle.y + x * l))
    path.line(to: CGPoint(x: middle.x + x * half, y: middle.y + y * half))
    path.line(to: CGPoint(x: middle.x - x * half, y: middle.y - y * half))
    path.close()
    Self.shape.setFill()
    path.fill()
  }

  private func dot(_ p: CGPoint, color: NSColor) {
    let r = line * 2.5
    color.setFill()
    NSBezierPath(ovalIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r)).fill()
  }

  private func stroke(_ path: NSBezierPath, _ width: CGFloat, _ color: NSColor) {
    color.setStroke()
    path.lineWidth = width
    path.stroke()
  }

  /// Under a line: it can be seen on a light picture too.
  private static let shade = NSColor.black.withAlphaComponent(0.35)
}

/// A dark plate with a stripe in the colour of its box.
struct BoxLabel {
  private let text: NSAttributedString
  private let color: NSColor
  private let look: BoxLook

  let size: CGSize

  private var stripe: CGFloat { max(1.5, look.size * 0.15) }
  private var pad: CGFloat { look.size * 0.4 }

  /// "car", " 4" in the colour of the box, and below it what a node has found.
  init(_ name: String, number: Int?, more: String = "", color: NSColor, look: BoxLook) {
    let strong = NSFont.monospacedDigitSystemFont(ofSize: look.size, weight: .semibold)
    let plain = NSFont.monospacedDigitSystemFont(ofSize: look.size, weight: .regular)
    let text = NSMutableAttributedString()
    func add(_ part: String, _ font: NSFont, _ color: NSColor) {
      text.append(
        NSAttributedString(string: part, attributes: [.font: font, .foregroundColor: color]))
    }
    add(name, strong, .white)
    if let number { add(" #\(number)", strong, color) }
    if !more.isEmpty { add("\n\(more)", plain, NSColor(white: 0.9, alpha: 1)) }
    self.text = text
    self.color = color
    self.look = look
    let size = text.size()
    self.size = CGSize(
      width: (size.width + max(1.5, look.size * 0.15) + look.size * 0.8).rounded(.up),
      height: (size.height + 2).rounded(.up))
  }

  /// Near its box, in the picture, and not on another label.
  func place(at box: CGRect, in picture: CGRect, taken: [CGRect]) -> CGRect? {
    let gap: CGFloat = 2
    let (above, below) = (box.minY - gap - size.height, box.maxY + gap)
    let right = box.maxX - size.width
    let places = [
      CGPoint(x: box.minX, y: above), CGPoint(x: right, y: above),
      CGPoint(x: box.minX, y: below), CGPoint(x: right, y: below),
      CGPoint(x: box.minX + gap, y: box.minY + gap),
    ]
    for place in places {
      let x = max(min(place.x, picture.maxX - size.width), picture.minX)
      let rect = CGRect(origin: CGPoint(x: x, y: place.y), size: size)
      if rect.minY >= picture.minY, rect.maxY <= picture.maxY,
        !taken.contains(where: { $0.intersects(rect) })
      {
        return rect
      }
    }
    return nil
  }

  func draw(in rect: CGRect) {
    NSGraphicsContext.saveGraphicsState()
    defer { NSGraphicsContext.restoreGraphicsState() }
    NSBezierPath(roundedRect: rect, xRadius: 2.5, yRadius: 2.5).addClip()
    NSColor(srgbRed: 0.05, green: 0.06, blue: 0.08, alpha: 0.8).setFill()
    rect.fill(using: .sourceOver)
    color.setFill()
    CGRect(x: rect.minX, y: rect.minY, width: stripe, height: rect.height).fill()
    text.draw(at: CGPoint(x: rect.minX + stripe + pad, y: rect.minY + 1))
  }
}

extension CGFloat {
  fileprivate func clamped(to range: ClosedRange<CGFloat>) -> CGFloat {
    Swift.min(Swift.max(self, range.lowerBound), range.upperBound)
  }
}
