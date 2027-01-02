import Foundation
import Testing

@testable import StudioUI

extension WindowTests {
  @MainActor @Suite(.serialized) struct LookTests {
    @Test func carsAndPlates() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_cars_plates.json"))
      defer { stage.close() }
      #expect(stage.document.flow.nodes.count == 13)
      try await stage.rest(400)
      try stage.picture("cars")
      try await stage.click(stage.node("cam"))
      #expect(stage.document.selected?.id == "cam")
      #expect(stage.document.isPanelOpen)
      try await stage.rest(400)
      try stage.picture("source")

      // the panel keeps clicks for itself
      try await stage.click(CGPoint(x: 400, y: stage.canvas.size.height - 290))
      try await stage.click(CGPoint(x: 200, y: stage.canvas.size.height - 100))
      #expect(stage.document.selected?.id == "cam" && stage.document.isPanelOpen)
      try await stage.click(CGPoint(x: 700, y: 400))
      #expect(stage.document.selection.isEmpty && !stage.document.isPanelOpen)
    }
  }
}
