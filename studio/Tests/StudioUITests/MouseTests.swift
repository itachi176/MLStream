import CoreGraphics
import FlowModel
import Foundation
import Testing

@testable import StudioUI

extension WindowTests {
  @MainActor @Suite(.serialized) struct MouseTests {
    /// The flow that counts cars, from nothing, with clicks and drags only.
    @Test func buildsTheCarCounter() async throws {
      let stage = try await Stage()
      defer { stage.close() }
      let document = stage.document

      try await stage.click(stage.group("Source"))
      try await stage.click(stage.row("source", in: "Source"))
      #expect(document.flow.nodes.map(\.id) == ["source"])

      // click: behind the chosen node
      try await stage.click(stage.group("Model"))
      try stage.picture("list")
      try await stage.click(stage.row("detect", in: "Model"))
      #expect(document.flow.wires == [Wire(from: WireEnd("source"), to: "detect")])

      // "+": a list with what works here
      try await stage.click(stage.output("detect"))
      #expect(stage.canvas.picker?.target == .after(WireEnd("detect")))
      try stage.picture("plus")
      try await stage.type("line")
      try stage.picture("typed")
      try await stage.click(stage.row(0))
      #expect(document.flow.wires.last == Wire(from: WireEnd("detect"), to: "line"))
      #expect(document.issues(of: "line").map(\.code).first == "needs-id")

      // the missing Track: dropped on the wire
      try await stage.click(stage.group("Model"))
      let wire = document.geometry.path(Wire(from: WireEnd("detect"), to: "line")).middle
      try await stage.drag(stage.row("track", in: "Model"), stage.canvas.point(wire))
      #expect(document.flow.inOrder == ["source", "detect", "track", "line"])
      #expect(!document.issues(of: "line").contains { !$0.isWarning })

      // dropped in an empty place, then wired by hand
      try await stage.click(stage.group("Rule"))
      try await stage.drag(stage.row("count", in: "Rule"), CGPoint(x: 640, y: 120))
      #expect(document.flow.wires(into: "count").isEmpty)
      try await stage.drag(stage.output("line"), stage.node("count"))
      #expect(document.flow.wires.last == Wire(from: WireEnd("line"), to: "count"))

      // a wire into nothing asks for the node
      try await stage.drag(stage.output("count"), CGPoint(x: 1000, y: 300))
      #expect(stage.canvas.picker?.target == .after(WireEnd("count")))
      try await stage.type("show")
      try await stage.click(stage.row(0))
      #expect(document.flow.inOrder == ["source", "detect", "track", "line", "count", "show"])
      #expect(document.report.issues.map(\.code) == ["empty"], "only the video is missing")
      try stage.picture("built")

      let last = document.flow
      while document.history.undoName != nil { document.undo() }
      #expect(document.flow.nodes.isEmpty)
      while document.history.redoName != nil { document.redo() }
      #expect(document.flow == last)
    }

    @Test func movesOnTheGrid() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_plates.json"))
      defer { stage.close() }
      let document = stage.document
      let ids = document.flow.nodes.map(\.id)
      let before = document.flow.places

      let from = stage.node(ids[0])
      try await stage.drag(from, CGPoint(x: from.x + 61, y: from.y + 90))
      let now = document.flow.places[ids[0]]!
      #expect(now != before[ids[0]])
      #expect(
        now.x.truncatingRemainder(dividingBy: 8) == 0
          && now.y.truncatingRemainder(dividingBy: 8) == 0)
      #expect(
        document.flow.places.filter { $0.key != ids[0] } == before.filter { $0.key != ids[0] })
      document.undo()
      #expect(document.flow.places == before)

      // all that a frame touches moves together
      let (a, b) = (stage.node(ids[0]), stage.node(ids[1]))
      try await stage.drag(CGPoint(x: a.x - 90, y: a.y - 60), CGPoint(x: b.x, y: b.y + 60))
      #expect(document.selection == [ids[0], ids[1]])
      try await stage.drag(a, CGPoint(x: a.x, y: a.y + 80))
      #expect(document.flow.places[ids[0]]!.y == document.flow.places[ids[1]]!.y)
      #expect(document.flow.places[ids[1]]!.y > before[ids[1]]!.y)
    }

    @Test func refusesACircle() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_plates.json"))
      defer { stage.close() }
      let document = stage.document
      let wires = document.flow.wires
      let order = document.flow.inOrder
      try await stage.drag(stage.output(order[2]), stage.node(order[1]))
      #expect(document.flow.wires == wires)
      #expect(document.note?.contains("circle") == true)
    }

    @Test func wiresCanBeChosenAndDeleted() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_plates.json"))
      defer { stage.close() }
      let document = stage.document
      let wire = document.flow.wires[0]
      let middle = stage.canvas.point(document.geometry.path(wire).middle)
      try await stage.click(CGPoint(x: middle.x, y: middle.y + 3))
      #expect(document.selectedWire == wire)
      try stage.picture("wire")
      try await stage.click(middle)
      #expect(!document.flow.wires.contains(wire))
      #expect(!document.report.issues.isEmpty)
    }

    @Test func worksWithKeysOnly() async throws {
      let stage = try await Stage(file: repo.appending(path: "configs/flow_plates.json"))
      defer { stage.close() }
      let document = stage.document
      let order = document.flow.inOrder
      try await stage.click(CGPoint(x: 700, y: 640))
      try await stage.type("\t")
      #expect(document.selection == [order[0]])
      try await stage.type("\u{F703}")
      #expect(document.selection == [order[1]])
      try await stage.type("\r")
      #expect(document.isPanelOpen)
      try await stage.type("+")
      #expect(stage.canvas.picker != nil)
      let count = document.flow.nodes.count + 1
      try await stage.type("count\r")
      #expect(document.flow.nodes.count == count && document.selected?.type == "count")
      try await stage.type("\u{7F}")
      #expect(document.flow.nodes.count == count - 1)
    }
  }
}
