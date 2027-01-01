import CoreGraphics
import FlowEngine
import FlowModel
import Foundation
import Testing

/// Flows that nobody thought of: the engine always answers, and who clicks
/// every repair gets to an end.
@Suite struct RandomFlowTests {
  private struct Dice: RandomNumberGenerator {
    var state: UInt64
    mutating func next() -> UInt64 {
      state &+= 0x9E37_79B9_7F4A_7C15
      var z = state
      z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
      z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
      return z ^ (z >> 31)
    }
  }

  @Test(.timeLimit(.minutes(1))) func clickingRepairsEnds() async throws {
    let engine = LiveEngine()
    let catalog = try await engine.catalog()
    let types = catalog.nodes.filter(\.isReady)
    let folder = URL.temporaryDirectory
    var dice = Dice(state: 7)
    var longest = Duration.zero
    var clicks = 0

    for _ in 0..<400 {
      var flow = Flow()
      for _ in 0..<Int.random(in: 1...14, using: &dice) {
        let type = types.randomElement(using: &dice)!
        let id = flow.add(type.type, at: .zero)
        for _ in 0..<Int.random(in: 0...2, using: &dice) {
          guard let from = flow.nodes.randomElement(using: &dice) else { continue }
          let port = catalog[from.type]!.ports.randomElement(using: &dice)
          flow.connect(Wire(from: WireEnd(from.id, port: port), to: id))
        }
      }
      let first = flow
      var seen: [Flow] = []
      while true {
        let start = ContinuousClock.now
        let issues = await engine.look(at: flow, folder: folder).issues
        longest = max(longest, ContinuousClock.now - start)
        guard let issue = issues.first(where: { $0.fix?.changesFlow == true }) else { break }
        let before = flow
        flow.apply(issue.fix!, to: issue.node, catalog: catalog)
        clicks += 1
        if flow == before || seen.contains(flow) || seen.count > 60 {
          Issue.record("\(issue) leads nowhere in \(first.text)")
          break
        }
        seen.append(before)
      }
    }
    print("RANDOM \(clicks) clicks, longest check \(longest)")
    #expect(longest < .milliseconds(100))
  }
}
