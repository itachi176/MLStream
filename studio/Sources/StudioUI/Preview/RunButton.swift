import SwiftUI

/// Runs the whole flow, as it will be used.
struct RunButton: View {
  let document: FlowDocument

  var body: some View {
    if document.play.isRunning {
      Button("Stop", systemImage: "stop.fill") { document.stopPlay() }
        .labelStyle(.titleAndIcon)
        .buttonStyle(MainButtonStyle())
        .disabled(document.play.state == .stopping)
    } else {
      Button("Run", systemImage: "play.fill") { document.startPlay() }
        .labelStyle(.titleAndIcon)
        .buttonStyle(MainButtonStyle())
        .disabled(!document.canPlay || document.isWrong)
        .help("Run the whole flow: Save writes and Send sends")
    }
  }
}
