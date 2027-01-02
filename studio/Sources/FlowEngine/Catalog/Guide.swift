import FlowModel

/// What the user has to do outside of the app, such as getting a model.
public struct Guide: Sendable, Equatable {
  public struct Step: Sendable, Equatable {
    public let say: String
    /// For Terminal.
    public let run: String?
  }

  public let about: String
  public let title: String
  public let say: String
  public let steps: [Step]

  public init(about: String, title: String, say: String, steps: [Step]) {
    self.about = about
    self.title = title
    self.say = say
    self.steps = steps
  }

  init?(_ json: JSONValue) {
    guard let o = json.objectValue, let about = o["about"]?.stringValue else { return nil }
    self.init(
      about: about, title: o["title"]?.stringValue ?? about, say: o["say"]?.stringValue ?? "",
      steps: (o["steps"]?.arrayValue ?? []).compactMap {
        guard let o = $0.objectValue, let say = o["say"]?.stringValue else { return nil }
        return Step(say: say, run: o["run"]?.stringValue)
      })
  }

  /// With the command of an issue where the guide leaves it open ("@").
  public func with(_ run: String?) -> Guide {
    Guide(
      about: about, title: title, say: say,
      steps: steps.map { Step(say: $0.say, run: $0.run == "@" ? run : $0.run) })
  }
}
