import FlowEngine
import FlowModel
import Foundation
import Testing

@testable import StudioUI

/// Home: the flows of the user, samples, and ways to a new flow.
@MainActor @Suite struct HomeTests {
  let folder: URL

  init() throws {
    folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
      .standardizedFileURL
    try Folders.make(folder.path(percentEncoded: false))
  }

  private func home(examples: [Example] = []) throws -> Workspace {
    Workspace(
      catalog: try FakeEngine().catalog(), engine: FakeEngine(),
      drafts: Drafts(folder: folder.appending(path: "drafts")), trusted: TrustedCode(),
      examples: examples)
  }

  private func write(_ name: String, called title: String? = nil) throws -> URL {
    let url = folder.appending(path: name)
    let flow = Flow(name: title, nodes: [Node(id: "a", type: "source")])
    return try FlowFile.create(flow, at: url).url
  }

  private func titles(_ workspace: Workspace) -> [String] { workspace.ownFlows.map(\.title) }

  @Test func beginsAtHomeWithNothing() throws {
    let workspace = try home()
    #expect(workspace.current == nil && workspace.documents.isEmpty)
    #expect(workspace.ownFlows.isEmpty, "no empty list for somebody new")
  }

  @Test func blankFlowHasASourceThatAsksForItsVideo() throws {
    let workspace = try home()
    workspace.new()
    let document = try #require(workspace.current)
    #expect(document.flow.nodes.map(\.type) == ["source"])
    #expect(document.isPanelOpen && document.shownSetting == "v")
    #expect(document.isUntouched && document.history.undoName == nil)
    #expect(workspace.ownFlows.isEmpty)
    // nothing to lose: no question
    workspace.close(document)
    #expect(workspace.closing == nil && workspace.documents.isEmpty && workspace.current == nil)
    // nor a tab that stays behind
    workspace.new()
    workspace.new()
    workspace.current!.add("blur", near: .zero)
    workspace.goHome()
    #expect(workspace.documents.map(\.title) == ["New flow 2"])
  }

  @Test func newFlowsHaveNamesOfTheirOwn() throws {
    let workspace = try home()
    workspace.new()
    workspace.new()
    workspace.new()
    #expect(workspace.documents.map(\.title) == ["New flow", "New flow 2", "New flow 3"])
    let example = Example(
      id: "1", flow: Flow(name: "Count", nodes: [Node(id: "a", type: "source")]))
    workspace.start(example)
    #expect(workspace.current?.title == "Count" && workspace.current?.isSaved == true)
    workspace.start(example)
    #expect(workspace.current?.title == "Count 2")
  }

  @Test func droppedOnHomeMakesAFlow() throws {
    let workspace = try home()
    #expect(workspace.take([folder.appending(path: "a.mp4")]))
    let document = try #require(workspace.current)
    #expect(document.flow.nodes.count == 1 && !document.isUntouched)
    #expect(workspace.ownFlows.first?.tag == .notSaved)
    // one more goes into the flow that is shown
    workspace.take([folder.appending(path: "b.mp4")])
    #expect(workspace.documents.count == 1)
    document.undo()
    document.undo()
    #expect(document.isUntouched)
  }

  @Test func remembersWhatWasOpenedAndSaved() async throws {
    let one = try write("one.json")
    let two = try write("two.json", called: "Shop door")
    do {
      let workspace = try home()
      workspace.open(one)
      workspace.open(two)
      workspace.new()
      let document = workspace.current!
      document.add("blur", near: .zero)
      #expect(titles(workspace) == ["New flow", "Shop door", "one"])
      #expect(workspace.save(document, as: folder.appending(path: "Gate.json")))
      #expect(workspace.ownFlows.first?.title == "Gate" && workspace.ownFlows.first?.tag == nil)
      for document in workspace.documents { workspace.close(document) }
      #expect(workspace.current == nil && workspace.ownFlows.count == 3)
      workspace.keepNow()
    }
    let workspace = try home()
    workspace.shelf.look()
    await workspace.shelf.settle()
    #expect(titles(workspace) == ["Gate", "Shop door", "one"])
    #expect(workspace.ownFlows[1].types == ["source"])
    #expect(workspace.ownFlows[1].say == "Edited just now")
    // used again: to the front, and not twice
    workspace.open(workspace.ownFlows[2])
    #expect(titles(workspace) == ["one", "Gate", "Shop door"])
    workspace.goHome()
    workspace.open(workspace.ownFlows[0])
    #expect(workspace.documents.count == 1 && workspace.current?.title == "one")
  }

  @Test func savedUnderTheNameOfItsFile() throws {
    let workspace = try home()
    workspace.start(
      Example(id: "1", flow: Flow(name: "Count cars", nodes: [Node(id: "a", type: "source")])))
    let document = workspace.current!
    #expect(workspace.save(document, as: folder.appending(path: "Gate 2.json")))
    #expect(document.title == "Gate 2" && document.isSaved)
    #expect(try FlowFile(reading: folder.appending(path: "Gate 2.json")).flow.name == "Gate 2")
    // what the panel offers for "a/b" is not another name
    document.edit("Rename") { $0.name = "In/out" }
    #expect(workspace.save(document, as: folder.appending(path: "In-out.json")))
    #expect(document.title == "In/out")
  }

  @Test func missingAndBrokenFilesSaySo() async throws {
    let gone = try write("gone.json")
    let broken = try write("broken.json")
    let workspace = try home()
    workspace.open(gone)
    workspace.open(broken)
    for document in workspace.documents { workspace.close(document) }
    let moved = folder.appending(path: "moved.json")
    try FileManager.default.moveItem(at: gone, to: moved)
    try Data("{".utf8).write(to: broken)
    workspace.shelf.look()
    await workspace.shelf.settle()
    #expect(workspace.ownFlows.map(\.tag) == [.unreadable, .missing])
    workspace.open(workspace.ownFlows[0])
    #expect(workspace.problem?.code == .flowUnreadable && workspace.current == nil)
    workspace.found(gone, at: moved)
    #expect(workspace.current?.title == "moved")
    #expect(titles(workspace) == ["moved", "broken"])
    workspace.shelf.remove(broken)
    #expect(titles(workspace) == ["moved"])
    #expect(FileManager.default.fileExists(atPath: broken.path()), "only out of the list")
  }

  @Test func duplicateIsAFileOfItsOwn() async throws {
    let url = try write("Gate.json", called: "Gate")
    let workspace = try home()
    workspace.open(url)
    workspace.current!.add("blur", near: .zero)
    workspace.duplicate(workspace.ownFlows[0])
    workspace.duplicate(try #require(workspace.ownFlows.first { $0.title == "Gate" }))
    await workspace.shelf.settle()
    #expect(titles(workspace) == ["Gate copy 2", "Gate copy", "Gate"])
    let copy = try FlowFile(reading: folder.appending(path: "Gate copy.json")).flow
    #expect(copy.nodes.count == 2 && copy.name == "Gate copy", "as it is in the app")
    #expect(try FlowFile(reading: url).flow.nodes.count == 1)
  }

  @Test func stepsGoThroughHome() throws {
    let workspace = try home()
    workspace.step(1)
    #expect(workspace.current == nil)
    workspace.new()
    workspace.new()
    workspace.step(1)
    #expect(workspace.current == nil)
    workspace.step(1)
    #expect(workspace.current === workspace.documents[0])
    workspace.step(-1)
    workspace.step(-1)
    #expect(workspace.current === workspace.documents[1])
  }

  @Test func untouchedFlowsDoNotComeBack() throws {
    do {
      let workspace = try home()
      workspace.new()
      workspace.new()
      workspace.current!.add("blur", near: .zero)
      workspace.keepNow()
    }
    let again = try home()
    #expect(again.documents.map(\.title) == ["New flow 2"])
    #expect(again.ownFlows.map(\.tag) == [.notSaved])
  }
}
