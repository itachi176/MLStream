import AppKit
import Testing

@testable import StudioUI

/// Boxes and labels on a test result.
@MainActor @Suite struct BoxLookTests {
  /// The engine has the same rule and the same list: test_mlosd.c knows that a
  /// person is 4DB5FF and a car 34E0A1.
  @Test func coloursAreThoseOfTheEngine() {
    let hex = { (name: String) -> Int in
      let c = BoxLook.color(of: name).usingColorSpace(.sRGB)!
      return [c.redComponent, c.greenComponent, c.blueComponent]
        .reduce(0) { $0 << 8 | Int(($1 * 255).rounded()) }
    }
    #expect(hex("person") == 0x4DB5FF && hex("car") == 0x34E0A1)
    let common = ["person", "bicycle", "car", "motorcycle", "bus", "truck", "plate", "text"]
    #expect(Set(common.map(BoxLook.colorIndex)).count == common.count)
  }

  @Test func labelsDoNotLieOnEachOther() throws {
    let look = BoxLook(width: 350)
    let picture = CGRect(x: 0, y: 0, width: 350, height: 200)
    let label = BoxLabel("car", number: 4, more: "left side", color: .white, look: look)
    var taken: [CGRect] = []
    for _ in 0..<3 {
      let place = label.place(
        at: CGRect(x: 100, y: 60, width: 120, height: 50), in: picture, taken: taken)
      taken.append(try #require(place))
    }
    for (i, a) in taken.enumerated() {
      #expect(picture.contains(a) && !taken.dropFirst(i + 1).contains { $0.intersects(a) })
    }
    // no room above, and too far right
    let corner = try #require(
      label.place(at: CGRect(x: 330, y: 0, width: 20, height: 20), in: picture, taken: []))
    #expect(picture.contains(corner))
    #expect(label.place(at: picture, in: CGRect(x: 0, y: 0, width: 9, height: 9), taken: []) == nil)
  }

  /// The middle of a small box stays free, in a small picture and when chosen.
  @Test(arguments: [false, true]) func smallBoxesAreNotCovered(isChosen: Bool) throws {
    let image = try #require(
      NSBitmapImageRep(
        bitmapDataPlanes: nil, pixelsWide: 40, pixelsHigh: 40, bitsPerSample: 8,
        samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
        bytesPerRow: 0, bitsPerPixel: 0))
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: image)
    BoxLook(width: 350).box(
      CGRect(x: 10, y: 10, width: 16, height: 12), color: .red, isChosen: isChosen)
    NSGraphicsContext.restoreGraphicsState()
    #expect((image.colorAt(x: 10, y: 24)?.alphaComponent ?? 0) > 0.3, "its edge")
    var free = 0
    for x in 12..<24 { free += image.colorAt(x: x, y: 24)?.alphaComponent == 0 ? 1 : 0 }
    #expect(free >= 10)
  }
}
