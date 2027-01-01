import FlowEngine
import FlowModel
import SwiftUI

/// Name of the flow, is it ready, and what is done to all of it.
struct FlowHeader: View {
  let document: FlowDocument
  @FocusState private var isNaming: Bool

  var body: some View {
    HStack(alignment: .top, spacing: 4) {
      VStack(alignment: .leading, spacing: 2) {
        TextField("Name of the flow", text: name)
          .textFieldStyle(.plain)
          .font(.system(size: 20, weight: .semibold))
          .focused($isNaming)
          .onSubmit { isNaming = false }
          .frame(maxWidth: 360)
          .fixedSize()
        FlowState(document: document)
          .font(.system(size: 13))
          .foregroundStyle(Look.ink2)
      }
      Spacer()
      StatusPill(document: document)
      IconButton("Undo", symbol: "arrow.uturn.backward") { document.undo() }
        .disabled(document.history.undoName == nil)
      if !document.isPreview {
        IconButton("Tidy up", symbol: "square.grid.2x2") {
          document.arrange()
          showAll()
        }
        .disabled(document.flow.nodes.isEmpty)
        IconButton("Show all", symbol: "arrow.up.left.and.arrow.down.right") { showAll() }
          .disabled(document.flow.nodes.isEmpty)
      }
    }
    .foregroundStyle(Look.ink)
    .padding(.leading, 24)
    .padding(.trailing, 16)
    .padding(.top, 8)
  }

  private func showAll() {
    document.canvas.showAll(document.flow, panelIsOpen: document.isPanelOpen)
  }

  private var name: Binding<String> {
    Binding(get: { document.title }) { new in
      if new != document.title { document.edit("Rename", key: "name") { $0.name = new } }
    }
  }
}

/// How many nodes, or how it runs. Only this is done again each second.
private struct FlowState: View {
  let document: FlowDocument

  var body: some View {
    let play = document.play
    HStack(spacing: 6) {
      switch play.state {
      case .idle:
        if document.isPreview, let ended = play.ended {
          Text(Self.say(ended))
        } else {
          Text("^[\(document.flow.nodes.count) node](inflect: true)")
        }
      case .starting: Text("Getting ready")
      case .stopping: Text("Stopping")
      case .running:
        Text("Running for \(Duration.seconds(play.seconds).formatted(.time(pattern: .minuteSecond)))")
        if let time = play.time {
          Text("·")
          Text("\(time.used.plain(1))" + (time.room.map { " of \($0.plain(0))" } ?? "") + " ms")
            .help("Time that the nodes need for an image, and time until the next image")
        }
      }
    }
    .monospacedDigit()
  }

  private static func say(_ ended: PlayEvent.End) -> String {
    switch ended {
    case .done: "Finished: the videos are over"
    case .stopped: "Stopped"
    case .error, .host: "Stopped by a problem"
    }
  }
}
