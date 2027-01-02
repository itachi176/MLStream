import SwiftUI

struct Choice: Identifiable, Hashable {
  let id: String
  let label: String

  init(_ id: String, _ label: String? = nil) {
    self.id = id
    self.label = label ?? id
  }
}

struct ChoiceGroup: Identifiable, Hashable {
  var id: String { title }
  let title: String
  let choices: [Choice]
}

/// Looks like a menu, opens a list with a search field: for names, which can be
/// many and are not all known.
struct ChoiceButton: View {
  let title: String
  var isWrong = false
  let groups: [ChoiceGroup]
  let chosen: Set<String>
  /// Stays open to choose several.
  var isMany = false
  /// What is typed can be taken, too.
  var takesAnything = true
  let pick: (String) -> Void
  @State private var isOpen = false

  var body: some View {
    Button {
      isOpen.toggle()
    } label: {
      FieldLabel(title: title).foregroundStyle(isWrong ? Look.red : Look.ink)
    }
    .buttonStyle(FieldButtonStyle(isWrong: isWrong))
    .accessibilityValue(title)
    .popover(isPresented: $isOpen, arrowEdge: .bottom) {
      ChoiceList(
        groups: groups, chosen: chosen, isMany: isMany, takesAnything: takesAnything
      ) { id in
        pick(id)
        if !isMany { isOpen = false }
      }
    }
  }
}

/// A white field with a border, as high as a text field.
struct FieldButtonStyle: ButtonStyle {
  var isWrong = false

  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(.system(size: 13))
      .padding(.horizontal, 9)
      .frame(height: 26)
      .background(configuration.isPressed ? Look.soft : Look.panel, in: .rect(cornerRadius: 6))
      .overlay {
        RoundedRectangle(cornerRadius: 6).strokeBorder(isWrong ? Look.red : Look.edge)
      }
      .contentShape(.rect)
  }
}
