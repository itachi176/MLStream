import FlowEngine
import FlowModel
import Foundation
import SwiftUI
import Testing

@testable import StudioUI

/// Finds nothing wrong, and knows one node that no engine has.
struct FakeEngine: Engine {
  static let json = """
    {"version": 1, "nodes": [
      {"type": "source", "title": "Source", "say": "Videos", "group": "Source", "ready": true,
       "settings": [{"key": "v", "label": "Files", "type": "json", "default": [], "editor": "files"}]},
      {"type": "blur", "title": "Blur", "say": "Hide faces", "group": "Magic", "ready": true,
       "settings": [
         {"key": "how", "label": "How", "type": "pick", "default": "soft",
          "options": [{"value": "soft", "label": "a little"}, {"value": "hard", "label": "a lot"}]},
         {"key": "odd", "label": "Odd", "type": "json", "default": null, "editor": "unheard"}]},
      {"type": "later", "title": "Later", "say": "", "group": "Magic", "ready": false}],
     "issues": []}
    """

  func catalog() throws -> Catalog { Catalog(try JSONValue(parsing: Self.json))! }
  func look(at flow: Flow, folder: URL) async -> FlowReport { FlowReport() }
  func still(of video: Video, at second: Double) async throws(StillProblem) -> Still {
    throw .host(.missing("fake"))
  }
  func test(
    _ flow: Flow, folder: URL, part: TestPart,
    progress: @escaping @MainActor @Sendable (Int) -> Void
  ) async -> TestResult { TestResult(problem: .missing("fake")) }
  func play(_ flow: Flow, folder: URL, on screen: PlayScreen) -> any Player { FakePlayer() }
  let passwords: any PasswordStore = MemoryPasswords()
}

struct FakePlayer: Player {
  let events = AsyncStream<PlayEvent> {
    $0.yield(.ended(.host(.missing("fake"))))
    $0.finish()
  }
  func set(_ node: String, _ settings: JSONObject) -> SetAnswer { .later }
  func stop() {}
}

@MainActor @Suite struct WorkspaceTests {
  let folder: URL
  let drafts: Drafts

  init() throws {
    folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
    try Folders.make(folder.path(percentEncoded: false))
    drafts = Drafts(folder: folder.appending(path: "drafts"))
  }

  /// As the app begins: at Home.
  private func home(examples: [Example] = []) throws -> Workspace {
    Workspace(
      catalog: try FakeEngine().catalog(), engine: FakeEngine(), drafts: drafts,
      trusted: TrustedCode(), examples: examples)
  }

  /// With an empty flow.
  private func workspace() throws -> Workspace {
    let workspace = try home()
    workspace.openTab(Flow())
    return workspace
  }

  private func write(_ text: String, _ name: String) throws -> URL {
    let url = folder.appending(path: name)
    try text.write(to: url, atomically: true, encoding: .utf8)
    return url
  }

  @Test func aNewNodeNeedsNoChangeHere() throws {
    let workspace = try workspace()
    let document = workspace.current!
    #expect(document.catalog.groups.map(\.name) == ["Source", "Magic"])
    #expect(document.catalog.groups[1].nodes.map(\.type) == ["blur"])
    document.add("blur", near: .zero)
    let type = document.catalog["blur"]!
    #expect(type.summary(of: document.flow["blur"]!) == "a little")
    document.set(type.settings[0], of: "blur", to: "hard")
    #expect(type.summary(of: document.flow["blur"]!) == "a lot")
    document.set(type.settings[0], of: "blur", to: "soft")
    #expect(document.flow["blur"]!.settings.isEmpty, "the default is not written")

    // an editor that nobody has heard of is a line of JSON, and is drawn
    document.set(type.settings[1], of: "blur", to: ["a": [1, 2]])
    let view = NSHostingView(
      rootView: SettingsForm(document: document, node: document.flow["blur"]!, type: type)
        .frame(width: 440, height: 300))
    view.frame = CGRect(x: 0, y: 0, width: 440, height: 300)
    view.layoutSubtreeIfNeeded()
    func fields(_ view: NSView) -> [String] {
      (view as? NSTextField).map { [$0.stringValue] } ?? view.subviews.flatMap(fields)
    }
    #expect(fields(view).contains { $0.contains(#""a""#) })
  }

  /// To the last byte, with every flow of the repository.
  @Test func savingChangesNothing() throws {
    let configs = repo.appending(path: "configs")
    let files = try FileManager.default.contentsOfDirectory(
      at: configs, includingPropertiesForKeys: nil
    )
    .filter { $0.lastPathComponent.hasPrefix("flow") && $0.pathExtension == "json" }
    #expect(files.count >= 2)
    let workspace = try workspace()
    for file in files {
      let text = try String(contentsOf: file, encoding: .utf8)
      let url = try write(text, file.lastPathComponent)
      workspace.open(url)
      let document = workspace.current!
      #expect(document.isSaved)
      #expect(workspace.save(document) { _ in nil })
      #expect(try String(contentsOf: url, encoding: .utf8) == text)

      // moved and back: other text, same content but for `ui`
      let id = document.flow.nodes[0].id
      document.move([id], by: CGSize(width: 80, height: 0))
      #expect(!document.isSaved)
      #expect(workspace.save(document) { _ in nil })
      var saved = try JSONValue(parsing: String(contentsOf: url, encoding: .utf8)).objectValue!
      #expect(saved["ui"] != nil)
      saved["ui"] = nil
      #expect(.object(saved) == (try JSONValue(parsing: text)))
    }
  }

  @Test func badFilesAreExplained() throws {
    let workspace = try workspace()
    workspace.open(try write("{\"version\": 1,\n \"nodes\": [}", "broken.json"))
    #expect(workspace.problem?.code == .flowUnreadable)
    #expect(workspace.problem?.detail.contains("broken.json, line 2") == true)
    workspace.open(try write("{\"version\": 7}", "new.json"))
    #expect(workspace.problem?.code == .flowNewer)
    workspace.open(folder.appending(path: "gone.json"))
    #expect(workspace.problem?.code == .flowUnreadable)
    #expect(workspace.documents.count == 1)
    for code in AppIssue.Code.allCases {
      let issue = AppIssue(code, "")
      #expect(!issue.title.isEmpty && !issue.help.isEmpty)
    }
  }

  @Test func anotherProgramChangedTheFile() throws {
    let workspace = try workspace()
    let url = try write("{\"version\": 1, \"name\": \"One\"}", "a.json")
    workspace.open(url)
    let document = workspace.current!
    document.edit("Rename") { $0.name = "Mine" }
    _ = try write("{\"version\": 1, \"name\": \"Theirs\"}", "a.json")
    #expect(!workspace.save(document) { _ in nil })
    #expect(workspace.changed === document)
    #expect(try String(contentsOf: url, encoding: .utf8).contains("Theirs"))

    workspace.takeFromFile(document)
    #expect(document.title == "Theirs" && document.isSaved)
    document.undo()
    #expect(document.title == "Mine")
    #expect(workspace.save(document, .always) { _ in nil })
    #expect(try String(contentsOf: url, encoding: .utf8).contains("Mine"))

    // nothing of ours to lose: taken when the user comes back
    _ = try write("{\"version\": 1, \"name\": \"Again\"}", "a.json")
    workspace.lookAgain()
    #expect(document.title == "Again")
  }

  @Test func closingAsksOnlyWhenNeeded() throws {
    let workspace = try workspace()
    let first = workspace.current!
    first.add("source", near: .zero)
    workspace.new()
    workspace.close(workspace.current!)
    #expect(workspace.closing == nil && workspace.documents.count == 1)
    workspace.close(first)
    #expect(workspace.closing === first && workspace.documents.count == 1)
    workspace.remove(first)
    #expect(workspace.documents.isEmpty && workspace.current == nil, "back at Home")
  }

  @Test func failedSaveKeepsTheChanges() throws {
    let workspace = try workspace()
    let document = workspace.current!
    document.add("source", near: .zero)
    #expect(!workspace.save(document, as: URL(filePath: "/no/such/place/a.json")))
    #expect(workspace.problem?.code == .saveFailed)
    #expect(document.file == nil && document.flow.nodes.count == 1 && !document.isSaved)
  }

  @Test func allIsThereAfterACrash() throws {
    let url = try write("{\"version\": 1, \"name\": \"Saved\"}", "b.json")
    do {
      let workspace = try workspace()
      workspace.current!.add("source", near: .zero)
      workspace.open(url)
      workspace.keepNow()
    }
    let again = try home()
    #expect(again.current == nil)
    #expect(again.documents.map(\.title) == ["New flow", "Saved"])
    #expect(again.documents[0].flow.nodes.count == 1 && !again.documents[0].isSaved)
    #expect(again.documents[1].isSaved)
  }

  @Test func videosAreFoundFromTheNewPlace() throws {
    let workspace = try workspace()
    _ = try write("", "clip.mp4")
    workspace.open(
      try write(
        #"{"version": 1, "nodes": [{"id": "a", "type": "source", "set": {"v": ["clip.mp4", "no.mp4"]}}]}"#,
        "c.json"))
    let document = workspace.current!
    let sub = folder.appending(path: "sub")
    try Folders.make(sub.path(percentEncoded: false))
    #expect(workspace.save(document, as: sub.appending(path: "c.json")))
    let paths = document.flow["a"]!.settings["v"]!.arrayValue!.compactMap(\.stringValue)
    #expect(paths.count == 2 && paths[1] == "no.mp4")
    #expect(paths[0].hasPrefix("/") && paths[0].hasSuffix("/clip.mp4"))
  }
}
