import FlowEngine
import FlowModel
import SwiftUI

/// The tests of Filter and If.
struct RulesField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting
  let rules: [Rule]

  var body: some View {
    let names = RuleNames(document: document, node: node.id)
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array(rules.enumerated()), id: \.offset) { i, rule in
        RuleRow(names: names, rule: rule) { new in
          var rules = rules
          rules[i] = new
          set(rules, key: "\(i)")
        } remove: {
          var rules = rules
          rules.remove(at: i)
          set(rules)
        }
      }
      Button("Add a test", systemImage: "plus") { set(rules + [names.first]) }
        .buttonStyle(AddButtonStyle())
    }
  }

  /// `key`: letters typed into one test are one step.
  private func set(_ rules: [Rule], key: String? = nil) {
    document.set(setting, of: node.id, to: JSONValue(rules), part: key)
  }
}

private struct RuleRow: View {
  let names: RuleNames
  let rule: Rule
  let change: (Rule) -> Void
  let remove: () -> Void

  var body: some View {
    let isNumber = names.isNumber(rule)
    HStack(spacing: 6) {
      ChoiceButton(
        title: names.say(rule), isWrong: !names.knows(rule), groups: names.groups,
        chosen: [RuleNames.id(rule.name, rule.isOfParent)]
      ) { change(names.rule(rule, with: $0)) }
      .accessibilityLabel("Value")
      PickField(
        name: "Comparison", choices: RuleNames.signs(isNumber: isNumber, now: rule.sign),
        selection: edit(\.sign))
      value(isNumber: isNumber)
      Spacer(minLength: 0)
      IconButton("Remove", symbol: "xmark", action: remove)
    }
    .padding(6)
    .background(Look.ground, in: .rect(cornerRadius: 8))
  }

  @ViewBuilder private func value(isNumber: Bool) -> some View {
    let words = names.words(rule)
    if isNumber {
      NumberField(
        value: rule.value.doubleValue, range: -.infinity...(.infinity), unit: nil,
        placeholder: "number"
      ) { number in
        if let number { edit(\.value).wrappedValue = .number(number) }
      }
    } else if !words.isEmpty && (rule.sign == "=" || rule.sign == "!=") {
      let word = rule.value.stringValue ?? rule.value.text
      ChoiceButton(
        title: word.isEmpty ? "choose" : word, groups: [ChoiceGroup(title: "", choices: words)],
        chosen: [word]
      ) { edit(\.value).wrappedValue = .string($0) }
      .accessibilityLabel("Compare with")
    } else {
      let isPattern = rule.sign == "like"
      TextField(
        isPattern ? "##@#####" : "text",
        text: Binding(get: { rule.value.stringValue ?? rule.value.text }) {
          edit(\.value).wrappedValue = .string($0)
        }
      )
      .textFieldStyle(.roundedBorder)
      .frame(minWidth: 60, maxWidth: 150)
      .help(isPattern ? "# is any digit, @ is any letter" : "")
    }
  }

  private func edit<T>(_ path: WritableKeyPath<Rule, T>) -> Binding<T> {
    Binding(get: { rule[keyPath: path] }) { new in
      var rule = rule
      rule[keyPath: path] = new
      change(rule)
    }
  }
}
