import AppKit
import FlowEngine
import FlowModel
import SwiftUI

@testable import StudioUI

/// The real window with the real engine, and a mouse that only it can see.
@MainActor
final class Stage {
  let workspace: Workspace
  let window: NSWindow
  private var number = 0

  var document: FlowDocument { workspace.current! }
  var canvas: CanvasState { document.canvas }

  /// With an empty flow, if it is not `atHome`.
  init(_ flow: Flow? = nil, file: URL? = nil, atHome: Bool = false, size: CGSize = CGSize(width: 1440, height: 900))
    async throws
  {
    NSApplication.shared.setActivationPolicy(.accessory)
    takeFirstClicks
    let engine = LiveEngine(passwords: MemoryPasswords())
    let catalog = try await engine.catalog()
    let folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
    workspace = Workspace(
      catalog: catalog, engine: engine, drafts: Drafts(folder: folder), trusted: TrustedCode(),
      examples: Example.all(in: AppFiles.examples))
    if let file { workspace.open(file) } else if !atHome { workspace.openTab(Flow()) }
    window = TestWindow(
      contentRect: CGRect(origin: .zero, size: size),
      styleMask: [.titled, .closable, .resizable, .miniaturizable, .fullSizeContentView],
      backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.titlebarAppearsTransparent = true
    window.toolbarStyle = .unified
    window.contentView = NSHostingView(rootView: MainView(workspace: workspace))
    window.setContentSize(size)
    window.orderFrontRegardless()
    window.makeKey()
    if let flow { document.edit("Test") { $0 = flow } }
    try await rest()
  }

  func close() { window.close() }

  /// Until the engine has answered and all is drawn.
  func rest(_ milliseconds: Int = 120) async throws {
    await workspace.current?.settle()
    try await Task.sleep(for: .milliseconds(milliseconds))
    await workspace.current?.settle()
  }

  // MARK: Mouse

  /// Points of the canvas, which fills the window.
  func send(_ type: NSEvent.EventType, _ point: CGPoint, _ flags: NSEvent.ModifierFlags = []) {
    let view = window.contentView!
    number += 1
    let inset = view.safeAreaInsets.top
    let event = NSEvent.mouseEvent(
      with: type, location: CGPoint(x: point.x, y: view.bounds.height - inset - point.y),
      modifierFlags: flags, timestamp: ProcessInfo.processInfo.systemUptime,
      windowNumber: window.windowNumber, context: nil, eventNumber: number, clickCount: 1,
      pressure: type == .leftMouseUp ? 0 : 1)!
    window.sendEvent(event)
  }

  /// A place in a picture of the window, as one of the canvas.
  func inWindow(_ point: CGPoint) -> CGPoint {
    CGPoint(x: point.x, y: point.y - window.contentView!.safeAreaInsets.top)
  }

  func click(_ point: CGPoint, _ flags: NSEvent.ModifierFlags = []) async throws {
    send(.leftMouseDown, point, flags)
    try await Task.sleep(for: .milliseconds(20))
    send(.leftMouseUp, point, flags)
    try await rest()
  }

  func drag(_ from: CGPoint, _ to: CGPoint, steps: Int = 12) async throws {
    send(.leftMouseDown, from)
    for i in 1...steps {
      let t = CGFloat(i) / CGFloat(steps)
      try await Task.sleep(for: .milliseconds(8))
      send(
        .leftMouseDragged, CGPoint(x: from.x + (to.x - from.x) * t, y: from.y + (to.y - from.y) * t)
      )
    }
    try await Task.sleep(for: .milliseconds(20))
    send(.leftMouseUp, to)
    try await rest()
  }

  func type(_ text: String) async throws {
    for character in text {
      for type in [NSEvent.EventType.keyDown, .keyUp] {
        let event = NSEvent.keyEvent(
          with: type, location: .zero, modifierFlags: [],
          timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber,
          context: nil, characters: String(character),
          charactersIgnoringModifiers: String(character), isARepeat: false,
          keyCode: Self.codes[character] ?? 0)!
        window.sendEvent(event)
      }
      try await Task.sleep(for: .milliseconds(15))
    }
    try await rest()
  }

  private static let codes: [Character: UInt16] = [
    "\r": 36, "\t": 48, "\u{7F}": 51, "\u{1B}": 53, "\u{F702}": 123, "\u{F703}": 124,
  ]

  // MARK: Places on the canvas

  /// A group at the left: 60 x 52, 4 apart.
  func group(_ name: String) -> CGPoint {
    let hasSource = document.flow.nodes.contains { $0.type == "source" }
    let names = document.catalog.groups.map(\.name).filter { $0 != "Source" || !hasSource }
    return CGPoint(x: 12 + 4 + 30, y: 92 + 4 + 26 + 56 * CGFloat(names.firstIndex(of: name)!))
  }

  /// A row in the open list, below the field and the name of the group.
  func row(_ i: Int) -> CGPoint {
    let point = canvas.pickerOrigin
    return CGPoint(x: point.x + 120, y: point.y + 41 + 6 + 24 + 23 + 48 * CGFloat(i))
  }

  func row(_ type: String, in group: String) -> CGPoint {
    let nodes = document.catalog.groups.first { $0.name == group }!.nodes
    return row(nodes.firstIndex { $0.type == type }!)
  }

  func node(_ id: String) -> CGPoint {
    let frame = document.geometry.frame(id)
    return canvas.point(CGPoint(x: frame.midX, y: frame.midY))
  }

  func output(_ id: String, port: String? = nil) -> CGPoint {
    canvas.point(document.geometry.output(WireEnd(id, port: port)))
  }

  // MARK: Picture

  /// The window as it is on the screen: `picture` leaves out what scrolls.
  func screenshot(_ name: String) throws {
    guard let folder = ProcessInfo.processInfo.environment["STUDIO_PICTURES"] else { return }
    let program = Process()
    program.executableURL = URL(filePath: "/usr/sbin/screencapture")
    program.arguments = ["-x", "-o", "-l\(window.windowNumber)", "\(folder)/\(name).png"]
    try program.run()
    program.waitUntilExit()
  }

  /// STUDIO_PICTURES=folder keeps pictures of the window there.
  func picture(_ name: String, of other: NSWindow? = nil) throws {
    guard let folder = ProcessInfo.processInfo.environment["STUDIO_PICTURES"] else { return }
    let view = (other ?? window).contentView!.superview!
    let image = view.bitmapImageRepForCachingDisplay(in: view.bounds)!
    view.cacheDisplay(in: view.bounds, to: image)
    try image.representation(using: .png, properties: [:])!
      .write(to: URL(filePath: folder).appending(path: "\(name).png"))
  }
}

/// Takes clicks although another app is in front.
private final class TestWindow: NSWindow {
  override var isKeyWindow: Bool { true }
  override var isMainWindow: Bool { true }
}

/// Also the views that SwiftUI makes inside.
@MainActor private let takeFirstClicks: Void = {
  let method = class_getInstanceMethod(NSView.self, #selector(NSView.acceptsFirstMouse(for:)))!
  let yes: @convention(block) (NSView, NSEvent?) -> Bool = { _, _ in true }
  method_setImplementation(method, imp_implementationWithBlock(yes))
}()

let repo = URL(filePath: #filePath).appending(path: "../../../..").standardizedFileURL

/// What is wrong with a flow, apart from models: somebody who has just cloned the
/// repository has none.
@MainActor func codes(_ document: FlowDocument) -> [String] {
  document.report.issues.map(\.code).filter { $0 != "model-missing" }
}
