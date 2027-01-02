import FlowEngine
import FlowModel
import SwiftUI

/// Points on a real picture of the source: a line, an area or a box, for all
/// videos or for one.
struct PlaceField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting
  let kind: PlaceShape.Kind
  let places: Places
  let isLarge: Bool
  @State private var source = 0
  @State private var second = 0.0
  @State private var ratio: CGFloat = 16 / 9

  var body: some View {
    let videos = document.videos(before: node.id)
    let video = videos.first { $0.id == source } ?? videos.first
    let number = video?.id ?? 0
    let state = video.flatMap { document.stills[$0.video, second] }
    let picture = PlacePicture(
      image: image(state), ratio: ratio, shape: shape(number), empty: empty
    ) { new in
      document.set(setting, of: node.id, to: value(new, number), part: "points")
    } end: {
      document.endTyping()
    }
    Group {
      if isLarge {
        VStack(alignment: .leading, spacing: 10) {
          HStack(spacing: 12) {
            if videos.count > 1 { whichVideo(videos, number) }
            about(state, hasVideo: video != nil)
            Spacer(minLength: 0)
            actions(number)
          }
          picture.frame(maxHeight: 560).frame(maxWidth: .infinity)
          time(video)
        }
      } else {
        HStack(alignment: .top, spacing: 12) {
          picture.frame(maxHeight: 164).layoutPriority(1)
          VStack(alignment: .leading, spacing: 8) {
            if videos.count > 1 { whichVideo(videos, number) }
            about(state, hasVideo: video != nil)
              .fixedSize(horizontal: false, vertical: true)
            actions(number)
          }
          .frame(minWidth: 130, maxWidth: .infinity, alignment: .leading)
        }
      }
    }
    .task(id: Wanted(video: video?.video, second: second)) {
      guard let video else { return }
      // the slider is still moving
      if second > 0 { try? await Task.sleep(for: .milliseconds(150)) }
      if !Task.isCancelled { await document.stills.load(video.video, at: second) }
    }
    .onChange(of: size(state), initial: true) { _, size in
      if let size { ratio = size.width / max(size.height, 1) }
    }
  }

  @ViewBuilder private func time(_ video: SourceVideo?) -> some View {
    if let length = video.flatMap({ document.stills.thumbnail($0.video)?.length }), length > 2 {
      HStack(spacing: 8) {
        Slider(value: $second, in: 0...max(length.rounded(.down) - 1, 1))
          .controlSize(.small)
          .accessibilityLabel("Time in the video")
        Text("\(Int(second)) s").font(.system(size: 12)).monospacedDigit()
          .foregroundStyle(Look.ink2).frame(width: 40, alignment: .trailing)
      }
    }
  }

  private struct Wanted: Hashable {
    let video: Video?
    let second: Double
  }

  @ViewBuilder private func whichVideo(_ videos: [SourceVideo], _ number: Int) -> some View {
    PickField(
      name: "Video",
      choices: videos.map { Choice(String($0.id), "Video \($0.id + 1): \($0.name)") },
      short: isLarge ? nil : "Video \(number + 1)",
      selection: Binding(get: { String(number) }, set: { source = Int($0) ?? 0 }))
    Toggle(
      "Only for this video",
      isOn: Binding(get: { places.hasOwn(number) }) { isOwn in
        var new = places
        new.setOwn(isOwn, number)
        document.endTyping()
        document.set(setting, of: node.id, to: new.value)
      }
    )
    .toggleStyle(.checkbox)
    .font(.system(size: 12))
    .disabled(places.points(of: number) == nil)
  }

  @ViewBuilder private func actions(_ number: Int) -> some View {
    if let shape = shape(number) {
      if kind == .line {
        Button("Turn around") {
          var new = shape
          new.points.reverse()
          put(new, number)
        }
        .buttonStyle(SmallButtonStyle())
      }
    } else if kind != .box {
      Button(kind == .line ? "Add a line" : "Add an area") { put(empty, number) }
        .buttonStyle(SmallButtonStyle())
    }
  }

  private var hint: String {
    switch kind {
    case .line: "Drag the ends. “in” is the way of the arrow."
    case .area:
      "Drag the points. Click a small dot for a new one, click a point twice to remove it."
    case .box: "Drag a corner, or draw a new box."
    }
  }

  private var empty: PlaceShape {
    PlaceShape(kind: kind, points: PlaceShape.start(kind), count: setting.count ?? 2...2)
  }

  private func shape(_ number: Int) -> PlaceShape? {
    places.points(of: number).map {
      PlaceShape(kind: kind, points: $0, count: setting.count ?? 2...2)
    }
  }

  private func put(_ shape: PlaceShape, _ number: Int) {
    document.endTyping()
    document.set(setting, of: node.id, to: value(shape, number))
  }

  private func value(_ shape: PlaceShape, _ number: Int) -> JSONValue {
    var new = places
    new.set(shape.points, of: number)
    return new.value
  }

  // MARK: Picture

  /// Why there is no picture, else how to draw.
  @ViewBuilder private func about(_ state: Stills.State?, hasVideo: Bool) -> some View {
    let isLoading = if case .loading = state { true } else { false }
    if let (title, detail) = message(state, hasVideo: hasVideo) {
      VStack(alignment: .leading, spacing: 2) {
        Text(title).fontWeight(.semibold)
        Text(detail).foregroundStyle(Look.ink2)
      }
      .font(.system(size: 12))
    } else {
      Text(isLoading ? "Getting a picture" : hint).font(.system(size: 12)).foregroundStyle(
        Look.ink2)
    }
  }

  private func image(_ state: Stills.State?) -> CGImage? {
    if case .ready(let still) = state { still.image } else { nil }
  }

  private func size(_ state: Stills.State?) -> CGSize? {
    if case .ready(let still) = state { still.size } else { nil }
  }

  private func message(_ state: Stills.State?, hasVideo: Bool) -> (String, String)? {
    if !hasVideo { return ("No video yet", "Choose one in Source to see it here.") }
    if case .failed(let title, let detail) = state { return (title, detail) }
    return nil
  }
}
