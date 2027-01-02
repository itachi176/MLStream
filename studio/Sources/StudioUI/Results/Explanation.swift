import FlowEngine
import FlowModel

/// Why nothing came out of a node, with the numbers of the test. The app knows
/// the editors of settings, not the nodes, so this works for new nodes too.
struct Explanation: Equatable, Identifiable {
  var id: String { node }
  let node: String
  /// "240 boxes came in, 0 passed."
  let text: String
  let help: String
  /// Where to change it.
  let setting: String?

  /// In the order of the flow: the first one is where to begin.
  static func all(
    _ images: [TestImage], of flow: Flow, catalog: Catalog, report: FlowReport
  ) -> [Explanation] {
    guard !images.isEmpty else { return [] }
    return flow.inOrder.compactMap { id in
      guard let node = flow[id], !node.isOff, let type = catalog[node.type], !type.isOutput,
        type.group != "Source"
      else { return nil }
      let results = images.compactMap { $0.nodes[id] }.filter(\.ran)
      guard !results.isEmpty else { return nil }
      return Maker(
        node: node, type: type, results: results,
        gives: report.nodes[id]?.gives ?? [],
        wired: Set(flow.wires(outOf: id).compactMap(\.from.port))
      ).make()
    }
  }
}

private struct Maker {
  let node: Node
  let type: NodeType
  let results: [NodeResult]
  let gives: [NodeReport.Value]
  let wired: Set<String>

  private var input: [Row] { results.flatMap(\.input) }
  private var output: [Row] { results.flatMap(\.output) }

  func make() -> Explanation? {
    for setting in type.settings where type.uses(setting, in: node) {
      switch setting.editor {
      case "labels": return nothingFound(setting)
      case "rules": return nothingPassed(setting)
      case "line", "area":
        if let said = nobodyThere(setting) { return said }
      default: continue
      }
    }
    return nothingCameOut()
  }

  private func say(_ text: String, _ help: String, _ setting: Setting?) -> Explanation {
    Explanation(node: node.id, text: text, help: help, setting: setting?.key)
  }

  private static func count(_ n: Int, _ one: String, _ many: String) -> String {
    "\(n) \(n == 1 ? one : many)"
  }

  private var boxes: String { Self.count(input.count, "box", "boxes") }
  private var images: String { Self.count(results.count, "image", "images") }

  // MARK: Kinds of nodes

  /// Detect. What came in goes out again, so more must come out.
  private func nothingFound(_ setting: Setting) -> Explanation? {
    guard output.count <= input.count else { return nil }
    let names = setting.value(in: node).arrayValue?.compactMap(\.stringValue) ?? []
    let what = names.isEmpty ? "Nothing was found" : "No " + Self.list(names, "or") + " was found"
    return say(
      "\(what) in \(results.count == 1 ? "this image" : "these \(images)").",
      names.isEmpty
        ? "Try a lower score, or another model."
        : "Try a lower score, or look for other things.", setting)
  }

  /// Filter and If.
  private func nothingPassed(_ setting: Setting) -> Explanation? {
    let rules = setting.value(in: node).rules ?? []
    let tests = rules.map { say($0) }.joined(separator: " ")
    if !type.ports.isEmpty {
      let taken = Set(results.compactMap(\.port))
      guard let port = type.ports.first(where: { wired.contains($0) && !taken.contains($0) })
      else { return nil }
      return say("None of the \(images) went to “\(port)”.", tests, setting)
    }
    guard output.isEmpty, !input.isEmpty else { return nil }
    return say("\(boxes) came in, 0 passed.", tests, setting)
  }

  /// "width is at least 60: here it was 12 to 48."
  private func say(_ rule: Rule) -> String {
    let isNumber = rule.value.doubleValue != nil
    let sign =
      RuleNames.signs(isNumber: isNumber, now: rule.sign).first { $0.id == rule.sign }?.label
      ?? rule.sign
    let verb = ["is", "is not", "has", "looks like"].contains(sign) ? sign : "is " + sign
    let text = rule.value.stringValue ?? rule.value.text
    let name = rule.isOfParent ? "\(rule.name) of the thing around it" : rule.name
    return "\(name) \(verb) \(text): \(seen(rule))."
  }

  private func seen(_ rule: Rule) -> String {
    let values: [JSONValue]
    if rule.isOfParent {
      values = input.compactMap { $0.json["parent"].flatMap(Row.init)?.value(rule.name) }
      // only the name and the id of it are known here
      if values.isEmpty { return "look at it in the node before" }
    } else {
      values =
        input.compactMap { $0.value(rule.name) } + results.compactMap { $0.values[rule.name] }
    }
    let numbers = values.compactMap(\.doubleValue)
    if let least = numbers.min(), let most = numbers.max() {
      let (a, b) = (JSONValue.number(least).text, JSONValue.number(most).text)
      return "here it was " + (a == b ? a : "\(a) to \(b)")
    }
    var texts: [String] = []
    for text in values.compactMap(\.stringValue) where !texts.contains(text) { texts.append(text) }
    return texts.isEmpty
      ? "none of them had “\(rule.name)”" : "here it was " + Self.list(texts, "or")
  }

  /// Line and Zone: numbers about the image that stay at 0.
  private func nobodyThere(_ setting: Setting) -> Explanation? {
    let isLine = setting.editor == "line"
    let counts = gives.filter { $0.isOfImage && $0.isNumber }.map(\.name)
    // Zone: the first is "in", the other one "outside"
    let names = isLine ? counts : Array(counts.prefix(1))
    let numbers = results.flatMap { r in names.compactMap { r.values[$0]?.doubleValue } }
    guard !input.isEmpty, !numbers.isEmpty, numbers.allSatisfy({ $0 == 0 }) else { return nil }
    let things = Set(input.compactMap(\.number)).count
    if isLine {
      guard things > 0 else { return nil }
      return say(
        "\(Self.count(things, "thing was", "things were")) followed, none crossed the line.",
        "See their ways in the picture, and move the line. Or test more seconds.", setting)
    }
    return say(
      things > 0
        ? "\(Self.count(things, "thing was", "things were")) followed, none was inside the area."
        : "None of the \(boxes) was inside the area.",
      "Move the area, or test another moment.", setting)
  }

  private func nothingCameOut() -> Explanation? {
    guard output.isEmpty, !input.isEmpty else { return nil }
    return say(
      "\(boxes) came in, none went out.", "Look at its settings, or test more seconds.", nil)
  }

  private static func list(_ texts: [String], _ word: String) -> String {
    let most = texts.prefix(3)
    if texts.count > 3 { return most.joined(separator: ", ") + " and \(texts.count - 3) more" }
    guard let last = most.last, most.count > 1 else { return most.first ?? "" }
    return most.dropLast().joined(separator: ", ") + " \(word) " + last
  }
}
