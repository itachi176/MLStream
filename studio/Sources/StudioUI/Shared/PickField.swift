import SwiftUI

/// A menu of a few known choices, drawn like the other fields.
struct PickField: View {
  let name: String
  let choices: [Choice]
  /// Shown, but not to choose.
  var later: Set<String> = []
  /// Instead of the name of the choice, where there is little room.
  var short: String?
  @Binding var selection: String

  var body: some View {
    Menu {
      // a Picker would put lines around them
      ForEach(choices) { choice in
        Toggle(
          choice.label,
          isOn: Binding(get: { choice.id == selection }) { _ in selection = choice.id }
        )
        .disabled(later.contains(choice.id))
      }
    } label: {
      FieldLabel(title: short ?? title)
    }
    .menuStyle(.button)
    .menuIndicator(.hidden)
    .buttonStyle(FieldButtonStyle())
    .fixedSize()
    .accessibilityLabel(name)
    .accessibilityValue(title)
  }

  /// What nobody knows is shown as it is.
  private var title: String {
    choices.first { $0.id == selection }?.label ?? (selection.isEmpty ? "choose" : selection)
  }
}

/// The text of a field that opens something.
struct FieldLabel: View {
  let title: String

  var body: some View {
    HStack(spacing: 6) {
      Text(title).lineLimit(1).truncationMode(.middle)
      Image(systemName: "chevron.down").font(.system(size: 9, weight: .semibold))
        .foregroundStyle(Look.ink2)
    }
  }
}
