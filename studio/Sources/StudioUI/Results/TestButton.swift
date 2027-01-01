import FlowEngine
import SwiftUI

/// Runs the flow on a few seconds of a video. The arrow: which ones.
struct TestButton: View {
  let document: FlowDocument
  @State private var isChoosing = false

  var body: some View {
    let test = document.test
    HStack(spacing: 1) {
      if test.isRunning {
        Button("Stop", systemImage: "stop.fill") { document.stopTest() }
          .labelStyle(.titleAndIcon)
          .buttonStyle(MainButtonStyle())
          .disabled(test.state == .stopping)
      } else {
        Button("Test", systemImage: "play.fill") { document.startTest() }
          .labelStyle(.titleAndIcon)
          .buttonStyle(MainButtonStyle(corners: .init(topLeading: 8, bottomLeading: 8)))
          .help("Run \(test.part.seconds.short) s of the video and look at each node")
        Button("What to test", systemImage: "chevron.down") { isChoosing.toggle() }
          .labelStyle(.iconOnly)
          .buttonStyle(
            MainButtonStyle(
              width: 26, corners: .init(bottomTrailing: 8, topTrailing: 8))
          )
          .help("Which video, and which seconds")
          .popover(isPresented: $isChoosing, arrowEdge: .bottom) {
            TestOptions(document: document) {
              isChoosing = false
              document.startTest()
            }
          }
      }
    }
    .disabled(document.flow.nodes.isEmpty)
  }
}

/// Which video, from where, how long.
private struct TestOptions: View {
  let document: FlowDocument
  let start: () -> Void

  private static let lengths = [1.0, 2, 5, 10]

  var body: some View {
    @Bindable var test = document.test
    let videos = document.testVideos
    let video = videos.first { $0.id == test.part.source } ?? videos.first
    VStack(alignment: .leading, spacing: 12) {
      if let video {
        if videos.count > 1 {
          PickField(
            name: "Video",
            choices: videos.map { Choice(String($0.id), "\($0.id + 1): \($0.name)") },
            selection: Binding(get: { String(video.id) }) {
              test.part.source = Int($0) ?? 0
              test.part.from = 0
            })
        } else {
          Text(video.name).font(.system(size: 13, weight: .semibold)).lineLimit(1)
        }
        switch video.video {
        case .file: file(video, $test.part)
        case .camera:
          Text("A camera is tested from now on.").font(.system(size: 12)).foregroundStyle(Look.ink2)
        }
        HStack {
          Text("For").font(.system(size: 13)).foregroundStyle(Look.ink2)
          Picker("For", selection: $test.part.seconds) {
            ForEach(lengths(test.part.seconds), id: \.self) { Text("\($0.short) s").tag($0) }
          }
          .pickerStyle(.segmented)
          .labelsHidden()
        }
        HStack {
          Spacer()
          Button("Test", systemImage: "play.fill", action: start)
            .labelStyle(.titleAndIcon)
            .buttonStyle(MainButtonStyle())
        }
      } else {
        Text("Choose a video or a camera in Source first.").font(.system(size: 13))
      }
    }
    .padding(16)
    .frame(width: 320)
    .foregroundStyle(Look.ink)
  }

  /// Also one that a repair has chosen.
  private func lengths(_ now: Double) -> [Double] {
    Self.lengths.contains(now) ? Self.lengths : (Self.lengths + [now]).sorted()
  }

  @ViewBuilder private func file(_ video: SourceVideo, _ part: Binding<TestPart>) -> some View {
    let second = part.wrappedValue.from
    let state = document.stills[video.video, second]
    ZStack {
      RoundedRectangle(cornerRadius: 8).fill(Look.soft)
      switch state {
      case .ready(let still):
        Image(decorative: still.image, scale: 1).resizable().scaledToFit()
      case .failed(let title, let detail):
        Text("\(title). \(detail)").font(.system(size: 12)).foregroundStyle(Look.ink2).padding(12)
      default: ProgressView().controlSize(.small)
      }
    }
    .frame(height: 162)
    .clipShape(.rect(cornerRadius: 8))
    .task(id: [Double(video.id), second]) {
      // the slider is still moving
      if second > 0 { try? await Task.sleep(for: .milliseconds(150)) }
      if !Task.isCancelled { await document.stills.load(video.video, at: second) }
    }
    if let length = document.stills.thumbnail(video.video)?.length, length > 1 {
      HStack(spacing: 8) {
        Text("From").font(.system(size: 13)).foregroundStyle(Look.ink2)
        Slider(
          value: Binding(get: { min(second, length) }) {
            part.wrappedValue.from = $0.rounded(.down)
          },
          in: 0...max(length.rounded(.down) - 1, 1)
        )
        .controlSize(.small)
        .accessibilityLabel("Start of the test")
        Text("\(second.short) s")
          .font(.system(size: 12).monospacedDigit())
          .foregroundStyle(Look.ink2)
          .frame(width: 44, alignment: .trailing)
      }
    }
  }
}
