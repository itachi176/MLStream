import FlowEngine
import FlowModel
import Foundation
import Testing

@Suite struct CatalogTests {
  @Test func readsAllThereIs() async throws {
    let catalog = try await LiveEngine().catalog()
    #expect(catalog.nodes.filter(\.isReady).count >= 16)
    #expect(catalog.issues.count >= 40)
    #expect(catalog.groups.map(\.name).starts(with: ["Source", "Model"]))
    #expect(catalog["if"]?.ports == ["yes", "no"])
    #expect(catalog["track"]?.needs == ["things"])
    for node in catalog.nodes where node.isReady {
      #expect(!node.title.isEmpty && !node.say.isEmpty)
      for setting in node.settings {
        #expect(!setting.label.isEmpty)
        if case .pick(let options) = setting.kind { #expect(!options.isEmpty) }
      }
    }
  }

  /// Every guide that an issue can lead to, with the command of that issue.
  @Test func guides() async throws {
    let catalog = try await LiveEngine().catalog()
    #expect(Set(catalog.guides.keys) == ["models", "python", "gstreamer", "app"])
    let guide = try #require(catalog.guides["models"]).with("/a/export.sh")
    #expect(guide.steps.compactMap(\.run) == ["brew install uv", "/a/export.sh"])
    #expect(!guide.title.isEmpty && !guide.say.isEmpty)
  }

  @Test func settingsThatDependOnOthers() async throws {
    let source = try #require(try await LiveEngine().catalog()["source"])
    let url = try #require(source.settings.first { $0.key == "url" })
    var node = Node(id: "a", type: "source")
    #expect(!source.uses(url, in: node))
    node.settings["from"] = "rtsp"
    #expect(source.uses(url, in: node))
  }
}
