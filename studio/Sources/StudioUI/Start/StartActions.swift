import FlowEngine
import FlowModel
import Foundation
import UniformTypeIdentifiers

/// The ways into a new flow.
extension Workspace {
  /// A flow with nothing but a Source, which asks for its video. Every flow
  /// needs one, and an empty canvas does not say how to go on.
  public func new() {
    var flow = Flow()
    let source = catalog.groups.first { $0.name == "Source" }?.nodes.first
    let id = source.map { flow.addSource($0.type) }
    openTab(flow)
    if let id {
      current?.choose(id, setting: source?.settings.first { $0.editor == "files" }?.key)
    }
  }

  func startCamera() {
    new()
    current?.addCamera()
  }

  /// What was dropped on the window. Flows are opened, videos go to the flow
  /// that is shown, or to a new one.
  @discardableResult
  func take(_ urls: [URL]) -> Bool {
    let flows = urls.filter { $0.pathExtension == "json" }
    let videos = urls.filter(\.isVideo)
    if !videos.isEmpty {
      if current == nil { new() }
      current?.addVideos(videos)
    }
    flows.forEach(open)
    return !flows.isEmpty || !videos.isEmpty
  }

  /// A copy of the sample flow: nothing that is done to it changes the sample.
  /// Without a video that is the first thing to choose.
  func start(_ example: Example, with videos: [URL] = []) {
    openTab(example.flow)
    guard let document = current else { return }
    if !videos.isEmpty {
      document.addVideos(videos)
    } else if let step = document.steps.first {
      document.go(to: step)
    }
  }
}

extension FlowDocument {
  /// In the Source that is there, else in a new one.
  func addVideos(_ urls: [URL]) {
    addSource("files", called: urls.count == 1 ? "Add Video" : "Add Videos") { now in
      .array(
        (now.arrayValue ?? []) + urls.map { .string(FilePaths.short($0, from: self.folder)) })
    }
  }

  /// The address is for the user to type.
  func addCamera() { addSource("cameras", called: "Add Camera") { $0 } }

  /// Of all settings of a Source, the one with this editor is used from now on.
  private func addSource(
    _ editor: String, called name: String, value: (JSONValue) -> JSONValue
  ) {
    guard
      let type = catalog.groups.first(where: { $0.name == "Source" })?.nodes.first(where: {
        $0.settings.contains { $0.editor == editor }
      }), let setting = type.settings.first(where: { $0.editor == editor })
    else { return }
    var id = ""
    edit(name) { flow in
      id = flow.nodes.first { $0.type == type.type }?.id ?? flow.addSource(type.type)
      for (key, value) in type.choices(for: setting) { flow.set(key, of: id, to: value) }
      guard let node = flow[id] else { return }
      let new = value(setting.value(in: node))
      if new != setting.standard { flow.set(setting.key, of: id, to: new) }
    }
    choose(id, setting: setting.key)
  }
}

extension URL {
  /// Something that a Source may be able to read.
  var isVideo: Bool {
    guard let type = UTType(filenameExtension: pathExtension) else { return false }
    return type.conforms(to: .movie) || type.conforms(to: .video) || type.conforms(to: .image)
  }
}
