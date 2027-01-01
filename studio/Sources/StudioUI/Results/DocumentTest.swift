import FlowEngine
import FlowModel
import Foundation

/// Running a test, and what its results say about the flow.
extension FlowDocument {
  /// The videos or cameras that can be tested.
  var testVideos: [SourceVideo] {
    flow.nodes.filter { !$0.isOff && catalog[$0.type]?.group == "Source" }.flatMap(videos(of:))
  }

  var canTest: Bool { !flow.nodes.isEmpty && !test.isRunning }

  /// Runs all that can run. `trusting`: the user has allowed the code.
  func startTest(trusting: Bool = false) {
    guard canTest else { return }
    let saving = finishTyping()
    let videos = testVideos
    if !videos.contains(where: { $0.id == test.part.source }) { test.part.source = 0 }
    test.begin()
    canvas.hasBar = true
    let (flow, folder, part) = (flow, folder, test.part)
    test.task = Task {
      defer {
        test.end()
        canvas.hasBar = test.isShown
      }
      await saving?.value
      let (works, problem) = await engine.partThatWorks(
        of: flow, folder: folder, source: part.source)
      guard let works else {
        if test.isDropped { return }
        test.fail(problem)
        if let problem { go(to: problem) }
        return
      }
      if !mayRun(works, trusting: trusting, again: { self.startTest(trusting: true) })
        || Task.isCancelled
      {
        return
      }
      onTest()
      let result = await engine.test(works, folder: folder, part: part) { [test] in test.came($0) }
      // values and words as they were, also if the flow has changed by now
      let report = await engine.look(at: works, folder: folder)
      let known = Set(self.report.issues.map(\.text))
      let new = TestResult(
        images: result.images, issues: Self.once(result.issues.filter { !known.contains($0.text) }),
        problem: result.problem)
      let said = await Task.detached { [catalog] in
        Explanation.all(new.images, of: works, catalog: catalog, report: report)
      }.value
      if test.isDropped { return }
      test.take(new, tested: flow, ran: works, left: problem, explanations: said)
      test.isOld = !self.flow.worksLike(flow)
      if let wrong = new.issues.first(where: { !$0.isWarning }) { go(to: wrong) }
    }
  }

  /// What is there by then is shown.
  func stopTest() {
    test.willStop()
    test.task?.cancel()
  }

  func closeTest() {
    test.isDropped = true
    stopTest()
    test.forget()
    canvas.hasBar = false
  }

  /// The same thing many times is said once.
  private static func once(_ issues: [Issue]) -> [Issue] {
    var seen: Set<String> = []
    return issues.filter { seen.insert("\($0.code) \($0.node ?? "") \($0.source ?? -1)").inserted }
  }

  // MARK: Code from somewhere else

  private func codes(in flow: Flow) -> [(node: Node, code: String)] {
    flow.nodes.flatMap { node -> [(Node, String)] in
      guard !node.isOff, let type = catalog[node.type] else { return [] }
      return type.settings.filter { $0.editor == "code" }.compactMap { setting in
        guard let code = setting.value(in: node).stringValue,
          code != setting.standard.stringValue
        else { return nil }
        return (node, code)
      }
    }
  }

  /// Asks the user if not. `again`: when they allow it.
  func mayRun(_ flow: Flow, trusting: Bool, again: @escaping @MainActor () -> Void) -> Bool {
    let codes = codes(in: flow)
    if trusting { codes.forEach { trusted.add($0.code) } }
    let new = codes.first { !trusted.contains($0.code) }?.node
    codeQuestion = new.map { CodeQuestion.Ask(node: $0, run: again) }
    trusted.keep(codes.map(\.code))
    return new == nil
  }

  func isTrusted(_ flow: Flow) -> Bool {
    codes(in: flow).allSatisfy { trusted.contains($0.code) }
  }

  /// Typing goes on from code that was trusted.
  func trustTyping(_ new: JSONValue, over old: JSONValue, _ setting: Setting) {
    guard setting.editor == "code", let new = new.stringValue, let old = old.stringValue else {
      return
    }
    if old == setting.standard.stringValue || trusted.contains(old) { trusted.add(new) }
  }

  /// For the next start of the app.
  func keepTrust() { trusted.keep(codes(in: flow).map(\.code)) }

  // MARK: On the canvas

  /// What the test says about a wire's beginning.
  struct WireCount: Equatable {
    var text: String
    /// Nothing went here.
    var isEmpty: Bool
  }

  /// nil: nothing is known, or it is a Source, whose images are not things.
  func count(at end: WireEnd) -> WireCount? {
    guard test.has(end.node), let image = test.image,
      let type = flow[end.node].flatMap({ catalog[$0.type] }),
      type.group != "Source", !type.isOutput, flow.wires.contains(where: { $0.from == end })
    else { return nil }
    guard let result = image.nodes[end.node], end.port == nil || result.port == end.port else {
      return WireCount(text: end.port == nil ? "" : end.port!, isEmpty: true)
    }
    let n = result.output.count
    if let port = end.port { return WireCount(text: "\(port) · \(n)", isEmpty: false) }
    return WireCount(
      text: Self.say(result, n, type: type, report: report.nodes[end.node]), isEmpty: n == 0)
  }

  /// "2 boxes", "2 ids", "1 inside"
  private static func say(
    _ result: NodeResult, _ n: Int, type: NodeType, report: NodeReport?
  ) -> String {
    if type.settings.contains(where: { $0.editor == "area" }),
      let value = report?.gives.first(where: { !$0.isOfImage && !$0.words.isEmpty })
    {
      let inside = result.output.filter { $0.json[value.name]?.stringValue == value.words[0] }.count
      return "\(inside) \(value.words[0])"
    }
    let new = result.output.filter { $0.number != nil }.count
    if new > 0, !result.input.isEmpty, result.input.allSatisfy({ $0.number == nil }) {
      return new == 1 ? "1 id" : "\(new) ids"
    }
    return n == 1 ? "1 box" : "\(n) boxes"
  }

  /// Did the shown image go along this wire? nil: no test.
  func isTaken(_ wire: Wire) -> Bool? {
    guard !test.isOld, let image = test.image, test.has(wire.from.node), test.has(wire.to) else {
      return nil
    }
    guard let result = image.nodes[wire.from.node], image.nodes[wire.to] != nil else {
      return false
    }
    return wire.from.port == nil || wire.from.port == result.port
  }

  func explanation(of id: String) -> Explanation? {
    test.isOld ? nil : test.explanations.first { $0.node == id }
  }
}
