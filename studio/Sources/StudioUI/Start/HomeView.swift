import FlowModel
import SwiftUI

/// Where the app begins: a new flow, the flows of the user, and samples.
struct HomeView: View {
  let workspace: Workspace
  @State private var search = ""
  /// More than can be seen at once.
  private static let many = 6

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 32) {
        begin
        if !workspace.ownFlows.isEmpty { own }
        if !workspace.examples.isEmpty { samples }
      }
      .frame(maxWidth: 1040)
      .padding(.horizontal, 32)
      .padding(.top, 28)
      .padding(.bottom, 32)
      .frame(maxWidth: .infinity)
    }
    .scrollBounceBehavior(.basedOnSize)
    .foregroundStyle(Look.ink)
    .background(Look.ground)
    .onAppear { workspace.shelf.look() }
    .accessibilityIdentifier("home")
  }

  private var begin: some View {
    VStack(alignment: .leading, spacing: 14) {
      HStack(alignment: .firstTextBaseline) {
        Text("Start a new flow").font(.system(size: 24, weight: .semibold))
          .accessibilityAddTraits(.isHeader)
        Spacer()
        Button("Open a file…") { FilePanels.chooseFlows().forEach(workspace.open) }
          .buttonStyle(QuietButtonStyle())
          .font(.system(size: 13, weight: .medium))
      }
      HStack(spacing: 14) {
        BlankCard(workspace: workspace)
        VideoCard(workspace: workspace)
        CameraCard(workspace: workspace)
      }
    }
  }

  private var own: some View {
    let all = workspace.ownFlows
    let found = search.isEmpty ? all : all.filter { $0.title.localizedStandardContains(search) }
    return VStack(alignment: .leading, spacing: 12) {
      HStack {
        SectionTitle("Your flows")
        Spacer()
        if all.count > Self.many { SearchField(text: $search) }
      }
      if found.isEmpty {
        Text("No flow is called \"\(search)\".")
          .font(.system(size: 13)).foregroundStyle(Look.ink2).padding(.vertical, 8)
      }
      CardGrid { ForEach(found) { OwnFlowCard(workspace: workspace, own: $0) } }
    }
  }

  private var samples: some View {
    VStack(alignment: .leading, spacing: 12) {
      VStack(alignment: .leading, spacing: 3) {
        SectionTitle("Samples")
        Text("Each opens as your own copy and shows you what to do.")
          .font(.system(size: 13)).foregroundStyle(Look.ink2)
      }
      CardGrid {
        ForEach(workspace.examples) { ExampleCard(workspace: workspace, example: $0) }
      }
    }
  }
}

private struct SectionTitle: View {
  let text: String

  init(_ text: String) { self.text = text }

  var body: some View {
    Text(text).font(.system(size: 16, weight: .semibold)).accessibilityAddTraits(.isHeader)
  }
}

private struct CardGrid<Cards: View>: View {
  @ViewBuilder let cards: Cards

  var body: some View {
    LazyVGrid(
      columns: [GridItem(.adaptive(minimum: 250), spacing: 14)], alignment: .leading, spacing: 14
    ) { cards }
  }
}

private struct SearchField: View {
  @Binding var text: String

  var body: some View {
    HStack(spacing: 6) {
      Image(systemName: "magnifyingglass").foregroundStyle(Look.ink2).accessibilityHidden(true)
      TextField("Find a flow", text: $text).textFieldStyle(.plain)
      if !text.isEmpty {
        Button("Clear", systemImage: "xmark.circle.fill") { text = "" }
          .labelStyle(.iconOnly).buttonStyle(.plain).foregroundStyle(Look.ink2)
      }
    }
    .font(.system(size: 13))
    .padding(.horizontal, 9)
    .frame(width: 200, height: 28)
    .background(Look.panel, in: .rect(cornerRadius: 8))
    .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Look.edge) }
  }
}
