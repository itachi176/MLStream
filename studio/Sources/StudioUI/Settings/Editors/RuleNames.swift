import FlowEngine
import FlowModel

/// What a test can be about, at this node.
@MainActor
struct RuleNames {
  let values: [NodeReport.Value]
  let things: [NodeReport.Things]
  let groups: [ChoiceGroup]
  /// Another node is at work on it: not known yet.
  private let isKnown: Bool

  init(document: FlowDocument, node: String) {
    let report = document.report.nodes[node]
    values = report?.values ?? []
    things = report?.things ?? []
    isKnown = report != nil
    let own = ValueChoices.groups(values, things: things, document: document) { Self.id($0, false) }
    // boxes inside boxes: a plate on a car
    let rows = values.filter { !$0.isOfImage }
    let around =
      things.count < 2 || rows.isEmpty
      ? []
      : [
        ChoiceGroup(
          title: "Of the thing around it",
          choices: Self.unique(rows.map(\.name)).map { Choice(Self.id($0, true), $0) })
      ]
    groups = own + around
  }

  static func id(_ name: String, _ isOfParent: Bool) -> String {
    (isOfParent ? "parent\u{1F}" : "") + name
  }

  private static func unique(_ names: [String]) -> [String] {
    var seen: Set<String> = []
    return names.filter { seen.insert($0).inserted }
  }

  func say(_ rule: Rule) -> String {
    if rule.name.isEmpty { return "choose" }
    return rule.isOfParent ? "\(rule.name) around it" : rule.name
  }

  private func value(_ name: String) -> NodeReport.Value? {
    values.first { $0.name == name } ?? values.first { $0.covers(name) }
  }

  func knows(_ rule: Rule) -> Bool { !isKnown || value(rule.name) != nil }

  /// One that we do not know: as its test says.
  func isNumber(_ rule: Rule) -> Bool {
    value(rule.name)?.isNumber ?? (rule.value.doubleValue != nil)
  }

  func words(_ rule: Rule) -> [Choice] {
    if rule.name == "name", value("name")?.from == nil {
      return Self.unique(things.flatMap { $0.names ?? [] }).map { Choice($0) }
    }
    return value(rule.name)?.words.map { Choice($0) } ?? []
  }

  /// The same test about another value: its comparison and text must fit.
  func rule(_ rule: Rule, with id: String) -> Rule {
    var new = rule
    new.isOfParent = id.hasPrefix(Self.id("", true))
    new.name = new.isOfParent ? String(id.dropFirst(Self.id("", true).count)) : id
    let isNumber = isNumber(new)
    if isNumber != self.isNumber(rule)
      || !Self.signs(isNumber: isNumber, now: nil).contains(where: { $0.id == new.sign })
    {
      new.sign = isNumber ? ">=" : "="
    }
    if isNumber, new.value.doubleValue == nil {
      new.value = .number(new.value.stringValue.flatMap(Double.init) ?? 1)
    } else if !isNumber, new.name != rule.name || new.value.stringValue == nil {
      new.value = .string(words(new).first?.id ?? "")
    }
    return new
  }

  /// A new test.
  var first: Rule {
    let empty = Rule(name: "", sign: "", value: "")
    return rule(empty, with: groups.first?.choices.first?.id ?? "name")
  }

  nonisolated static func signs(isNumber: Bool, now: String?) -> [Choice] {
    let signs =
      isNumber
      ? [
        Choice(">=", "at least"), Choice("<=", "at most"), Choice("=", "is"),
        Choice("!=", "is not"),
      ]
      : [
        Choice("=", "is"), Choice("!=", "is not"), Choice("has", "has"),
        Choice("like", "looks like"),
      ]
    guard let now, !signs.contains(where: { $0.id == now }) else { return signs }
    return signs + [Choice(now)]
  }
}
