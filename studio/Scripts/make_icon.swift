// Draws studio/App/AppIcon.icns: three nodes and their wires.
// Usage: swift studio/Scripts/make_icon.swift
import AppKit

let app = URL(filePath: #filePath).appending(path: "../../App").standardizedFileURL
let work = URL.temporaryDirectory.appending(path: "AppIcon-\(UUID().uuidString).iconset")
try FileManager.default.createDirectory(at: work, withIntermediateDirectories: true)

func color(_ hex: UInt32) -> CGColor {
  CGColor(
    srgbRed: CGFloat(hex >> 16 & 0xFF) / 255, green: CGFloat(hex >> 8 & 0xFF) / 255,
    blue: CGFloat(hex & 0xFF) / 255, alpha: 1)
}

/// On a board of 1024 points, from the top left.
func draw(_ c: CGContext) {
  let board = CGPath(
    roundedRect: CGRect(x: 100, y: 100, width: 824, height: 824), cornerWidth: 186,
    cornerHeight: 186, transform: nil)
  c.saveGState()
  c.setShadow(offset: CGSize(width: 0, height: -10), blur: 24, color: CGColor(gray: 0, alpha: 0.28))
  c.addPath(board)
  c.setFillColor(color(0xFFFFFF))
  c.fillPath()
  c.restoreGState()
  c.addPath(board)
  c.clip()
  c.drawLinearGradient(
    CGGradient(
      colorsSpace: nil, colors: [color(0xFFFFFF), color(0xE9ECF1)] as CFArray, locations: nil)!,
    start: CGPoint(x: 0, y: 100), end: CGPoint(x: 0, y: 924), options: [])

  // wires: from the first node to the two others
  c.setStrokeColor(color(0x15181D))
  c.setLineWidth(26)
  c.setLineCap(.round)
  for y in [352.0, 672.0] {
    c.move(to: CGPoint(x: 400, y: 512))
    c.addCurve(
      to: CGPoint(x: 620, y: y), control1: CGPoint(x: 510, y: 512),
      control2: CGPoint(x: 510, y: y))
  }
  c.strokePath()

  for (x, y, hex) in [(298.0, 512.0, 0x15181D), (706, 352, 0x2479E0), (706, 672, 0xD65A17)] {
    c.addPath(
      CGPath(
        roundedRect: CGRect(x: x - 102, y: y - 102, width: 204, height: 204), cornerWidth: 54,
        cornerHeight: 54, transform: nil))
    c.setFillColor(color(UInt32(hex)))
    c.fillPath()
  }
  // the first one plays a video
  c.move(to: CGPoint(x: 268, y: 462))
  c.addLine(to: CGPoint(x: 350, y: 512))
  c.addLine(to: CGPoint(x: 268, y: 562))
  c.closePath()
  c.setFillColor(color(0xFFFFFF))
  c.fillPath()
}

for size in [16, 32, 128, 256, 512] {
  for scale in [1, 2] {
    let pixels = size * scale
    let c = CGContext(
      data: nil, width: pixels, height: pixels, bitsPerComponent: 8, bytesPerRow: 0,
      space: CGColorSpace(name: CGColorSpace.sRGB)!,
      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    c.translateBy(x: 0, y: CGFloat(pixels))
    c.scaleBy(x: CGFloat(pixels) / 1024, y: -CGFloat(pixels) / 1024)
    draw(c)
    let name = "icon_\(size)x\(size)\(scale == 2 ? "@2x" : "").png"
    try NSBitmapImageRep(cgImage: c.makeImage()!).representation(using: .png, properties: [:])!
      .write(to: work.appending(path: name))
  }
}
let tool = try Process.run(
  URL(filePath: "/usr/bin/iconutil"),
  arguments: [
    "-c", "icns", work.path(percentEncoded: false), "-o",
    app.appending(path: "AppIcon.icns").path(percentEncoded: false),
  ])
tool.waitUntilExit()
try FileManager.default.removeItem(at: work)
exit(tool.terminationStatus)
