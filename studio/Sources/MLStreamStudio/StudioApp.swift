import FlowEngine
import FlowModel
import StudioUI
import SwiftUI

@main
struct StudioApp: App {
  @NSApplicationDelegateAdaptor private var delegate: AppDelegate

  var body: some Scene {
    Window("MLStream Studio", id: "main") {
      switch delegate.state {
      case .starting: Color.clear
      case .ready(let workspace): MainView(workspace: workspace)
      case .failed(let issue):
        ContentUnavailableView(
          issue.title, systemImage: "exclamationmark.triangle",
          description: Text("\(issue.detail) \(issue.help)"))
      }
    }
    .defaultSize(width: 1440, height: 900)
    .windowToolbarStyle(.unified)
    .commands { StudioCommands(workspace: delegate.workspace) }
  }
}

@MainActor @Observable
final class AppDelegate: NSObject, NSApplicationDelegate {
  enum State {
    case starting
    case ready(Workspace)
    case failed(AppIssue)
  }

  private(set) var state = State.starting
  /// Files that came before the engine was ready.
  @ObservationIgnored private var waiting: [URL] = []

  var workspace: Workspace? {
    if case .ready(let workspace) = state { workspace } else { nil }
  }

  func applicationDidFinishLaunching(_ notification: Notification) {
    // started from a terminal there is no bundle that says so
    NSApp.setActivationPolicy(.regular)
    NSApp.activate()
    AppFiles.setModelPath()
    Task {
      let engine = LiveEngine()
      do {
        let workspace = Workspace(
          catalog: try await engine.catalog(), engine: engine,
          examples: Example.all(in: AppFiles.examples))
        waiting.forEach(workspace.open)
        state = .ready(workspace)
      } catch {
        state = .failed(AppIssue(.engineMissing, String(describing: error)))
      }
    }
  }

  func application(_ application: NSApplication, open urls: [URL]) {
    if let workspace { urls.forEach(workspace.open) } else { waiting += urls }
  }

  func applicationDidBecomeActive(_ notification: Notification) { workspace?.lookAgain() }
  func applicationWillTerminate(_ notification: Notification) { workspace?.keepNow() }
  func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}
