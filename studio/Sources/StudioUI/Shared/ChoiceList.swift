import SwiftUI

/// Names to choose from. Arrows and Return work, too.
struct ChoiceList: View {
  static let rowHeight: CGFloat = 28
  private static let searchesFrom = 9

  let groups: [ChoiceGroup]
  let chosen: Set<String>
  let isMany: Bool
  let takesAnything: Bool
  let pick: (String) -> Void
  @State private var search = ""
  @State private var marked: String?
  @FocusState private var isSearching: Bool

  var body: some View {
    let shown = shown
    VStack(alignment: .leading, spacing: 0) {
      if hasSearch {
        TextField(takesAnything ? "Find or type a name" : "Find", text: $search)
          .textFieldStyle(.plain)
          .font(.system(size: 13))
          .focused($isSearching)
          .padding(.horizontal, 12)
          .frame(height: 36)
          .onKeyPress(.downArrow) { mark(1, in: shown) }
          .onKeyPress(.upArrow) { mark(-1, in: shown) }
          .onKeyPress(.return) {
            if let id = marked ?? shown.first?.choices.first?.id, !search.isEmpty || marked != nil {
              pick(id)
              search = ""
            }
            return .handled
          }
        Divider()
      }
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 0) {
          ForEach(shown) { group in
            if !group.title.isEmpty {
              Text(group.title)
                .font(.system(size: 11, weight: .medium))
                .foregroundStyle(Look.ink2)
                .padding(.horizontal, 8)
                .padding(.top, 8)
                .padding(.bottom, 2)
            }
            ForEach(group.choices) { row($0) }
          }
          if shown.isEmpty {
            Text(groups.isEmpty ? "Type a name" : "No such name")
              .font(.system(size: 12))
              .foregroundStyle(Look.ink2)
              .padding(8)
          }
        }
        .padding(6)
      }
      .frame(maxHeight: 280)
      .fixedSize(horizontal: false, vertical: true)
    }
    .frame(width: 240)
    .background(Look.panel)
    .foregroundStyle(Look.ink)
    .onAppear { isSearching = true }
    .onChange(of: search) { marked = nil }
  }

  private func row(_ choice: Choice) -> some View {
    Button {
      pick(choice.id)
      search = ""
    } label: {
      HStack(spacing: 7) {
        Image(systemName: "checkmark")
          .font(.system(size: 10, weight: .bold))
          .opacity(chosen.contains(choice.id) ? 1 : 0)
        Text(choice.label).font(.system(size: 13)).lineLimit(1)
        Spacer(minLength: 0)
      }
      .padding(.horizontal, 8)
      .frame(height: Self.rowHeight)
      .contentShape(.rect)
    }
    .buttonStyle(RowStyle(isMarked: marked == choice.id))
    .accessibilityAddTraits(chosen.contains(choice.id) ? .isSelected : [])
  }

  private var hasSearch: Bool {
    takesAnything || groups.reduce(0) { $0 + $1.choices.count } >= Self.searchesFrom
  }

  private var shown: [ChoiceGroup] {
    let text = search.trimmingCharacters(in: .whitespaces)
    if text.isEmpty { return groups.filter { !$0.choices.isEmpty } }
    var found = groups.map { group in
      ChoiceGroup(
        title: group.title,
        choices: group.choices.filter { $0.label.localizedStandardContains(text) })
    }.filter { !$0.choices.isEmpty }
    if takesAnything, !groups.contains(where: { $0.choices.contains { $0.label == text } }) {
      found.append(ChoiceGroup(title: "New", choices: [Choice(text, "Use “\(text)”")]))
    }
    return found
  }

  private func mark(_ step: Int, in groups: [ChoiceGroup]) -> KeyPress.Result {
    let ids = groups.flatMap(\.choices).map(\.id)
    guard !ids.isEmpty else { return .handled }
    let now = marked.flatMap(ids.firstIndex) ?? (step > 0 ? -1 : ids.count)
    marked = ids[min(max(now + step, 0), ids.count - 1)]
    return .handled
  }
}

private struct RowStyle: ButtonStyle {
  let isMarked: Bool
  @State private var isHovered = false

  func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .background(isHovered || isMarked ? Look.soft : .clear, in: .rect(cornerRadius: 6))
      .onHover { isHovered = $0 }
  }
}
