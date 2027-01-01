/// What a sample flow says about itself, in `ui` of its file: the engine does
/// not read it.
///
///     "guide": {"say": "How many cars ...", "steps": [
///       {"say": "Choose your video", "node": "source", "setting": "v"},
///       {"say": "Test it", "do": "test"}]}
public struct FlowGuide: Sendable, Equatable {
  public enum Task: Sendable, Equatable {
    /// Look at this setting, and change it if need be. `was`: what the sample
    /// has there.
    case set(node: String, setting: String, was: JSONValue?)
    case test
    case run
  }

  public struct Step: Sendable, Equatable {
    public let say: String
    public let task: Task
  }

  static let key = "guide"

  /// One sentence: what the flow is for.
  public let say: String
  public let steps: [Step]

  /// Steps that we do not know are left out.
  init?(_ json: JSONValue?) {
    guard let o = json?.objectValue, let steps = o["steps"]?.arrayValue else { return nil }
    say = o["say"]?.stringValue ?? ""
    self.steps = steps.compactMap { step in
      guard let o = step.objectValue, let say = o["say"]?.stringValue else { return nil }
      if let node = o["node"]?.stringValue, let setting = o["setting"]?.stringValue {
        return Step(say: say, task: .set(node: node, setting: setting, was: o["was"]))
      }
      return switch o["do"]?.stringValue {
      case "test": Step(say: say, task: .test)
      case "run": Step(say: say, task: .run)
      default: nil
      }
    }
  }
}
