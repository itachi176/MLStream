import FlowEngine
import SwiftUI

/// What is on the card of a flow: its nodes, its name, and a tag if there is
/// something to say about it.
struct FlowFace<Line: View>: View {
  let looks: [NodeLook]
  let title: String
  var tag: FlowTag?
  @ViewBuilder let line: Line

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      NodeRow(looks: looks)
      VStack(alignment: .leading, spacing: 3) {
        HStack(spacing: 8) {
          Text(title).font(.system(size: 14, weight: .semibold)).lineLimit(1)
          Spacer(minLength: 0)
          if let tag { FlowTagView(tag: tag) }
        }
        .frame(height: 20)
        line.font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
      .multilineTextAlignment(.leading)
    }
  }
}

enum FlowTag: String {
  case sample = "Sample"
  case running = "Running"
  case notSaved = "Not saved"
  case missing = "Not found"
  case unreadable = "Cannot be read"

  fileprivate var color: Color {
    switch self {
    case .sample: Look.shape
    case .running: Look.green
    case .notSaved: Look.ink2
    case .missing, .unreadable: Look.orange
    }
  }
}

private struct FlowTagView: View {
  let tag: FlowTag

  var body: some View {
    Text(tag.rawValue)
      .font(.system(size: 11, weight: .medium))
      .foregroundStyle(tag.color)
      .padding(.horizontal, 7)
      .frame(height: 20)
      .background(tag.color.opacity(0.1), in: .capsule)
      .fixedSize()
  }
}

/// The nodes as small tiles on one wire.
private struct NodeRow: View {
  let looks: [NodeLook]
  private static let most = 7

  var body: some View {
    HStack(spacing: 0) {
      let shown = looks.prefix(looks.count > Self.most ? Self.most - 1 : Self.most)
      ForEach(Array(shown.enumerated()), id: \.offset) { i, look in
        if i > 0 { Rectangle().fill(Look.wire).frame(width: 5, height: 1.5) }
        NodeTile(look: look, size: 22)
      }
      if looks.count > shown.count {
        Text("+\(looks.count - shown.count)")
          .font(.system(size: 11, weight: .medium))
          .foregroundStyle(Look.ink2)
          .padding(.leading, 6)
      }
    }
    .frame(height: 22)
    .accessibilityHidden(true)
  }
}
