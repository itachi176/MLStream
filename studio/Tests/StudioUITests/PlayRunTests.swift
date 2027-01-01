import FlowEngine
import FlowModel
import Testing

@testable import StudioUI

/// What a running flow says, and when it is over.
@MainActor @Suite struct PlayRunTests {
  private let play = PlayRun()

  init() {
    play.begin()
    play.take(.started)
  }

  private func say(_ code: String, _ text: String = "", source: Int? = nil, isWarning: Bool = true) {
    play.take(
      .issue(Issue(code: code, text: text, node: "in", isWarning: isWarning, source: source)))
  }

  private var codes: [String] { play.problems.map(\.issue.code) }

  @Test func theSameIsOneLine() {
    for i in 1...5 { say("camera-offline", "trying again (\(i))", source: 1) }
    say("camera-offline", source: 0)
    #expect(play.problems.map(\.count) == [5, 1])
    #expect(play.problems[0].issue.text == "trying again (5)", "the newest words")
    // it can be anything: other words are another problem
    say("failed", "a")
    say("failed", "b")
    #expect(play.problems.count == 4)
  }

  @Test func aCameraThatIsBackIsNoProblem() {
    play.take(.stats(PlayStats(perSecond: [30, 30], images: [30, 30])))
    say("camera-offline", source: 1)
    say("stuck")
    play.take(.stats(PlayStats(perSecond: [0, 0], images: [30, 30])))
    #expect(codes == ["camera-offline", "stuck"])
    // the other camera goes on
    play.take(.stats(PlayStats(perSecond: [30, 0], images: [60, 30])))
    #expect(codes == ["camera-offline"])
    play.take(.stats(PlayStats(perSecond: [30, 3], images: [90, 33])))
    #expect(codes.isEmpty)
  }

  @Test func errorsStayAfterTheEnd() {
    say("camera-offline", source: 0)
    say("disk-full", isWarning: false)
    play.take(.stats(PlayStats(perSecond: [30], images: [30])))
    play.take(.ended(.error))
    #expect(codes == ["disk-full"])
    #expect(!play.isRunning && play.ended == .error)
    play.begin()
    #expect(play.problems.isEmpty && play.ended == nil && play.isRunning)
  }

  @Test func timeOfAnImage() {
    #expect(play.time == nil)
    play.take(.stats(PlayStats(perSecond: [25, 10], images: [25, 10], times: ["a": 8, "b": 2.5])))
    #expect(play.time?.used == 10.5 && play.time?.room == 40)
  }

  @Test func aResultOnOneLine() throws {
    let row = { (text: String) in try #require(try JSONValue(parsing: text).objectValue) }
    #expect(
      try DoneRow.say(
        row(#"{"video_time": 12.34, "source": 0, "name": "car", "id": 7, "box": [1, 2, 3, 4], "score": 0.8, "plate": "29A-12345", "plate score": 0.9}"#))
        == "12.3 s · car 7 · 29A-12345")
    #expect(try DoneRow.say(row(#"{"video_time": 2, "image": 60, "in": 4}"#)) == "2.0 s · in 4")
  }
}
