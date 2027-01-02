import FlowEngine
import FlowModel
import SwiftUI

/// Which node? What works at this place comes first.
struct NodePicker: View {
  static let size = CGSize(width: 300, height: 380)

  let document: FlowDocument
  let picker: CanvasState.Picker
  @State private var search = ""
  @State private var marked = 0
  @FocusState private var isSearching: Bool

  var body: some View {
    let sections = sections
    let all = sections.flatMap(\.nodes)
    VStack(spacing: 0) {
      TextField("Find a node", text: $search)
        .textFieldStyle(.plain)
        .font(.system(size: 13))
        .focused($isSearching)
        .padding(.horizontal, 14)
        .frame(height: 40)
        .onKeyPress(.downArrow) { mark(1, of: all.count) }
        .onKeyPress(.upArrow) { mark(-1, of: all.count) }
        .onKeyPress(.escape) {
          document.canvas.picker = nil
          return .handled
        }
        .onKeyPress(.return) {
          if all.indices.contains(marked) { document.pick(all[marked]) }
          return .handled
        }
      Divider()
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 2) {
          ForEach(sections) { section in
            Text(section.name)
              .font(.system(size: 11, weight: .medium))
              .foregroundStyle(Look.ink2)
              .padding(.horizontal, 8)
              .padding(.top, 8)
            ForEach(section.nodes) { type in
              NodePickerRow(
                document: document, type: type,
                isMarked: all.indices.contains(marked) && all[marked] == type)
            }
          }
          if all.isEmpty {
            Text("No node with this name")
              .font(.system(size: 12))
              .foregroundStyle(Look.ink2)
              .padding(8)
          }
        }
        .padding(6)
      }
    }
    .frame(width: Self.size.width)
    .frame(maxHeight: Self.size.height)
    .fixedSize(horizontal: false, vertical: true)
    .floating()
    .onAppear { isSearching = true }
    .onChange(of: search) { marked = 0 }
  }

  private func mark(_ step: Int, of count: Int) -> KeyPress.Result {
    marked = min(max(marked + step, 0), max(count - 1, 0))
    return .handled
  }

  struct Section: Identifiable {
    var id: String { name }
    let name: String
    let nodes: [NodeType]
  }

  private var sections: [Section] {
    let groups = document.catalog.groups
      .filter { picker.group == nil || picker.group == $0.name }
      .filter { picker.target == nil || $0.name != "Source" }
      .map { Section(name: $0.name, nodes: $0.nodes.filter(matches)) }
    guard let target = picker.target else { return groups.filter { !$0.nodes.isEmpty } }
    let later = groups.flatMap(\.nodes).filter { !document.isReady($0, for: target) }
    return
      (groups.map { group in
        Section(name: group.name, nodes: group.nodes.filter { !later.contains($0) })
      } + [Section(name: "Needs another node first", nodes: later)])
      .filter { !$0.nodes.isEmpty }
  }

  private func matches(_ type: NodeType) -> Bool {
    search.isEmpty || type.title.localizedStandardContains(search)
      || type.say.localizedStandardContains(search)
  }
}

/// Click to add, or drag to a place.
private struct NodePickerRow: View {
  let document: FlowDocument
  let type: NodeType
  let isMarked: Bool
  @State private var isHovered = false

  var body: some View {
    HStack(spacing: 10) {
      NodeTile(look: NodeLook.of(type), size: 30)
      VStack(alignment: .leading, spacing: 1) {
        Text(type.title).font(.system(size: 13, weight: .semibold)).foregroundStyle(Look.ink)
        Text(type.say).font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
      .lineLimit(1)
      Spacer(minLength: 0)
    }
    .padding(.horizontal, 8)
    .frame(height: 46)
    .background(isHovered || isMarked ? Look.soft : .clear, in: .rect(cornerRadius: 8))
    .contentShape(.rect)
    .onHover { isHovered = $0 }
    .gesture(
      DragGesture(minimumDistance: 0, coordinateSpace: .named(FlowCanvas.space))
        .onChanged { value in
          let way = hypot(value.translation.width, value.translation.height)
          if document.canvas.carried != nil || way > 6 { document.carry(type, to: value.location) }
        }
        .onEnded { _ in
          if document.canvas.carried != nil { document.dropCarried() } else { document.pick(type) }
        }
    )
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("\(type.title), \(type.say)")
    .accessibilityAddTraits(.isButton)
    .accessibilityAction { document.pick(type) }
  }
}
