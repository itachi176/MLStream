import FlowEngine
import FlowModel
import SwiftUI

/// Images a second of each video or camera.
struct SpeedCard: View {
  let document: FlowDocument

  var body: some View {
    let stats = document.play.stats
    let videos = document.testVideos
    PreviewCard(title: "Speed", detail: "images a second") {
      if stats.images.isEmpty {
        Text("Waiting for the first image").font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
      ForEach(Array(stats.images.enumerated()), id: \.offset) { i, images in
        HStack(alignment: .firstTextBaseline) {
          Text(videos.indices.contains(i) ? videos[i].name : "Video \(i + 1)")
            .lineLimit(1)
            .truncationMode(.middle)
          Spacer(minLength: 12)
          Text("\(images) images").font(.system(size: 12)).foregroundStyle(Look.ink2)
          Text(stats.perSecond.indices.contains(i) ? stats.perSecond[i].plain(1) : "0.0")
            .fontWeight(.semibold)
            .frame(width: 48, alignment: .trailing)
        }
        .font(.system(size: 13))
        .monospacedDigit()
        .accessibilityElement(children: .combine)
      }
      if let delay = stats.delay {
        HStack {
          Text("Delay of the cameras")
          Spacer()
          Text("\(delay.plain(2)) s").monospacedDigit()
        }
        .font(.system(size: 12))
        .foregroundStyle(Look.ink2)
      }
    }
  }
}

/// How long each node takes, and the way to its settings.
struct TimesCard: View {
  let document: FlowDocument

  var body: some View {
    let times = document.play.stats.times
    let most = times.values.max() ?? 0
    let slowest =
      times.filter { $0.value > 0 }.count > 1 ? times.first { $0.value == most }?.key : nil
    PreviewCard(title: "Nodes", detail: times.isEmpty ? "" : "time for each image") {
      VStack(spacing: 2) {
        ForEach(document.flow.inOrder.compactMap { document.flow[$0] }) { node in
          TimeRow(
            document: document, node: node, time: times[node.id],
            part: most > 0 ? (times[node.id] ?? 0) / most : 0, isSlowest: node.id == slowest)
        }
      }
      .padding(.horizontal, -6)
      .padding(.bottom, -4)
    }
  }
}

private struct TimeRow: View {
  let document: FlowDocument
  let node: Node
  let time: Double?
  let part: Double
  let isSlowest: Bool
  @State private var isHovered = false

  var body: some View {
    let type = document.catalog[node.type]
    Button {
      document.choose(node.id)
    } label: {
      HStack(spacing: 9) {
        NodeTile(look: NodeLook.of(type), size: 24)
        VStack(alignment: .leading, spacing: 3) {
          HStack(alignment: .firstTextBaseline, spacing: 6) {
            Text(type?.title ?? node.type)
              .font(.system(size: 13, weight: isSlowest ? .semibold : .regular))
            if isSlowest { Text("slowest").font(.system(size: 12)).foregroundStyle(Look.ink2) }
            Spacer(minLength: 0)
            Text(say).font(.system(size: 12)).monospacedDigit()
              .foregroundStyle(isSlowest ? Look.ink : Look.ink2)
          }
          if time != nil {
            GeometryReader { box in
              Capsule().fill(Look.soft)
              Capsule().fill(isSlowest ? Look.ink : Look.wire)
                .frame(width: max(box.size.width * part, part > 0 ? 3 : 0))
            }
            .frame(height: 3)
          }
        }
        Image(systemName: "chevron.right").font(.system(size: 10, weight: .semibold))
          .foregroundStyle(Look.ink2).opacity(isHovered ? 1 : 0.35)
      }
      .padding(.horizontal, 6)
      .frame(height: 38)
      .background(isHovered ? Look.ground : .clear, in: .rect(cornerRadius: 8))
      .contentShape(.rect)
    }
    .buttonStyle(.plain)
    .onHover { isHovered = $0 }
    .help("Settings of \(type?.title ?? node.type)")
    .accessibilityIdentifier("time.\(node.id)")
  }

  private var say: String {
    if node.isOff { return "Off" }
    return time.map { $0 > 0 && $0 < 0.1 ? "< 0.1 ms" : "\($0.plain(1)) ms" } ?? ""
  }
}
