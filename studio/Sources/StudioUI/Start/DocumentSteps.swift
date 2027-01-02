import FlowEngine
import FlowModel

/// The steps of a sample flow: which are done, and what comes next.
extension FlowDocument {
  struct Step: Identifiable, Equatable {
    let id: Int
    let say: String
    let task: FlowGuide.Task
    let isDone: Bool
  }

  /// Those about a node that is not there any more are left out.
  var steps: [Step] {
    (flow.guide?.steps ?? []).enumerated().compactMap { i, step in
      if case .set(let node, _, _) = step.task, flow[node] == nil { return nil }
      return Step(id: i, say: step.say, task: step.task, isDone: isDone(step.task))
    }
  }

  /// The first that is left. nil: all is done.
  var nextStep: Step? { steps.first { !$0.isDone } }

  private func isDone(_ task: FlowGuide.Task) -> Bool {
    switch task {
    case .set(let id, let key, let was):
      guard let node = flow[id], !report.issues.contains(where: { $0.node == id && !$0.isWarning })
      else { return false }
      let value = node.settings[key]
      let isOwn = was == nil ? value?.isEmpty == false : value != was
      return isOwn || seen.contains(id) || !videos(of: node).isEmpty
    case .test: return !test.images.isEmpty || play.hasRun
    case .run: return play.hasRun
    }
  }

  func go(to step: Step) {
    switch step.task {
    case .set(let node, let key, _): choose(node, setting: key)
    case .test: startTest()
    case .run: startPlay()
    }
  }

  func hideSteps() { edit("Hide Steps") { $0.dropGuide() } }
}

extension JSONValue {
  fileprivate var isEmpty: Bool {
    self == .null || arrayValue?.isEmpty == true || stringValue?.isEmpty == true
  }
}
