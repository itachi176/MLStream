import AppKit
import FlowEngine
import FlowModel
import UniformTypeIdentifiers

/// The system's windows to choose files.
@MainActor
enum FilePanels {
  enum Kind { case video, model, names, other }

  static func kind(of setting: Setting?) -> Kind {
    switch setting?.editor {
    case "files": .video
    case "model": .model
    default: .other
    }
  }

  static func chooseFile(like old: String?, kind: Kind, in folder: URL) -> URL? {
    let panel = NSOpenPanel()
    panel.message = old.map { "Where is \(($0 as NSString).lastPathComponent)?" } ?? "Choose a file"
    set(panel, kind, folder)
    return panel.runModal() == .OK ? panel.url : nil
  }

  static func chooseFiles(kind: Kind, in folder: URL) -> [URL] {
    let panel = NSOpenPanel()
    panel.allowsMultipleSelection = true
    set(panel, kind, folder)
    return panel.runModal() == .OK ? panel.urls : []
  }

  /// A flow that is not where it was.
  static func findFlow(_ url: URL) -> URL? {
    let panel = NSOpenPanel()
    panel.message = "Where is \(url.lastPathComponent)?"
    panel.allowedContentTypes = [.json]
    return panel.runModal() == .OK ? panel.url : nil
  }

  static func chooseFlows() -> [URL] {
    let panel = NSOpenPanel()
    panel.allowedContentTypes = [.json]
    panel.allowsMultipleSelection = true
    return panel.runModal() == .OK ? panel.urls : []
  }

  static func placeToSave(_ name: String, in folder: URL?) -> URL? {
    let panel = NSSavePanel()
    panel.allowedContentTypes = [.json]
    panel.nameFieldStringValue = name.replacing("/", with: "-") + ".json"
    panel.directoryURL = folder ?? AppFiles.flows
    return panel.runModal() == .OK ? panel.url : nil
  }

  static func placeForResults(_ name: String, in folder: URL) -> URL? {
    let panel = NSSavePanel()
    panel.allowedContentTypes = ["csv", "jsonl"].compactMap { UTType(filenameExtension: $0) }
    panel.allowsOtherFileTypes = true
    panel.nameFieldStringValue = name
    panel.directoryURL = folder
    return panel.runModal() == .OK ? panel.url : nil
  }

  /// Chosen in a Finder window.
  static func show(_ file: URL) { NSWorkspace.shared.activateFileViewerSelecting([file]) }

  private static func set(_ panel: NSOpenPanel, _ kind: Kind, _ folder: URL) {
    panel.directoryURL = folder
    switch kind {
    case .video: panel.allowedContentTypes = [.movie, .video, .image]
    case .model:
      panel.allowedContentTypes = ["mlpackage", "mlmodelc", "mlmodel"]
        .compactMap { UTType(filenameExtension: $0) }
    case .names: panel.allowedContentTypes = [.plainText]
    case .other: break
    }
  }
}
