import AppKit
import FlowModel
import Foundation
import Testing

@testable import StudioUI

extension WindowTests {
  /// Pictures of the settings of every node, with STUDIO_PICTURES.
  @MainActor
  @Suite(.serialized, .enabled(if: ProcessInfo.processInfo.environment["STUDIO_PICTURES"] != nil))
  struct PanelPictures {
    @Test func allNodes() async throws {
      let video = repo.appending(path: "samples/deepstream/sample_720p.mp4").path(
        percentEncoded: false)
      let other = repo.appending(path: "samples/deepstream/sample_walk.mov").path(
        percentEncoded: false)
      var flow = try Flow(
        text: """
          {"version": 1, "name": "All", "nodes": [
            {"id": "source", "type": "source", "set": {"v": ["\(video)", "\(other)", "no.mp4"]}},
            {"id": "detect", "type": "detect", "set": {"look": ["car", "truck", "bus"]}},
            {"id": "track", "type": "track"}, {"id": "line", "type": "line"},
            {"id": "zone", "type": "zone"}, {"id": "crop", "type": "crop"},
            {"id": "plate", "type": "detect", "set": {"m": "plate"}},
            {"id": "readtext", "type": "readtext"}, {"id": "classify", "type": "classify"},
            {"id": "best", "type": "best"},
            {"id": "count", "type": "count"},
            {"id": "filter", "type": "filter", "set": {"if": [
              {"f": "name", "op": "=", "v": "car"}, {"f": "text", "op": "like", "v": "##@#####"},
              {"f": "width", "op": ">=", "v": 60, "of": "parent"}]}},
            {"id": "python", "type": "python", "set": {"gives": [{"name": "speed", "type": "number"}]}},
            {"id": "if", "type": "if", "set": {"if": [{"f": "in Area 1", "op": ">=", "v": 1}]}},
            {"id": "show", "type": "show"}, {"id": "save", "type": "save"}, {"id": "send", "type": "send"}],
           "wires": [["source", "detect"], ["detect", "track"], ["track", "line"], ["line", "zone"],
            ["zone", "crop"], ["crop", "plate"], ["plate", "readtext"], ["readtext", "classify"],
            ["classify", "best"], ["best", "count"], ["count", "filter"], ["filter", "python"],
            ["python", "if"], ["if:yes", "show"], ["if:yes", "save"], ["if:no", "send"]]}
          """)
      flow.arrange()
      let stage = try await Stage(flow)
      defer { stage.close() }
      for node in flow.nodes {
        stage.document.choose(node.id)
        try await stage.rest(node.id == "source" || node.type == "line" ? 1500 : 500)
        try stage.picture("panel-\(node.id)")
      }

      // the big window of a line
      stage.document.choose("line")
      try await stage.rest(500)
      let view = stage.window.contentView!
      try await stage.click(
        CGPoint(x: 926, y: view.bounds.height - view.safeAreaInsets.top - 202))
      try await stage.rest(900)
      if let sheet = stage.window.attachedSheet {
        try stage.picture("large", of: sheet)
        stage.window.endSheet(sheet)
      }
    }
  }
}
