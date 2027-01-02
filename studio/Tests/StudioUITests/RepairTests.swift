import FlowEngine
import FlowModel
import Foundation
import Testing

@testable import StudioUI

extension WindowTests {
  /// The buttons next to issues, with the real engine.
  @MainActor @Suite(.serialized) struct RepairTests {
    @Test func addsWhatIsMissingAndBack() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      let document = stage.document
      document.add("source", near: .zero)
      document.add("line", near: .zero)
      try await stage.rest()
      var clicks = 0
      while let issue = document.report.issues.first(where: { $0.fix?.changesFlow == true }) {
        #expect(document.label(of: issue.fix!, for: issue) != nil)
        let before = document.flow
        document.apply(issue.fix!, of: issue)
        await document.settle()
        #expect(document.report.issues.contains(issue) == false)
        document.undo()
        #expect(document.flow == before)
        document.redo()
        await document.settle()
        clicks += 1
        if clicks > 10 { break }
      }
      #expect(
        document.flow.inOrder.map { document.flow[$0]!.type } == [
          "source", "detect", "track", "line", "show",
        ])
      #expect(document.report.issues.map(\.code) == ["empty"])
      try await stage.rest(300)
      try stage.picture("repaired")
    }

    @Test func leadsToTheSetting() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      let document = stage.document
      document.add("source", near: .zero)
      try await stage.rest()
      document.selection = []
      let issue = try #require(document.report.issues.first { $0.code == "empty" })
      document.go(to: issue)
      #expect(document.selected?.type == "source" && document.isPanelOpen)
      #expect(document.shownSetting == "v")
    }

    @Test func makesTheFolder() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      let document = stage.document
      let folder = URL.temporaryDirectory.appending(path: "studio-\(UUID().uuidString)")
      document.edit("Test") { flow in
        let source = flow.add("source", at: .zero)
        let save = flow.add("save", after: WireEnd(source))
        flow.set(
          "file", of: save, to: .string(folder.appending(path: "a.csv").path(percentEncoded: false))
        )
      }
      await document.settle()
      let issue = try #require(document.report.issues.first { $0.code == "folder-missing" })
      document.apply(try #require(issue.fix), of: issue)
      await document.settle()
      #expect(!document.report.issues.contains { $0.code == "folder-missing" })
    }

    @Test func choosesAnotherFile() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_cars_plates.json"))
      defer { stage.close() }
      let document = stage.document
      let issue = try #require(document.report.issues.first { $0.code == "file-missing" })
      guard case .chooseFile(let setting, let old, _) = issue.fix else {
        Issue.record("\(issue)")
        return
      }
      document.replaceFile(old, with: URL(filePath: #filePath), setting: setting, of: issue.node!)
      await document.settle()
      #expect(!document.report.issues.contains { $0.code == "file-missing" })
      document.undo()
      await document.settle()
      #expect(document.report.issues.contains(issue))
    }
  }
}
