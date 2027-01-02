import FlowEngine
import FlowModel
import SwiftUI

/// The same image with more room, and its table below.
struct LargeResult: View {
  let document: FlowDocument
  let id: String
  let side: TestRun.Side
  let close: () -> Void

  var body: some View {
    let test = document.test
    VStack(alignment: .leading, spacing: 12) {
      HStack(spacing: 12) {
        Text("\(side == .input ? "Input" : "Output") of \(document.title(of: id))")
          .font(.system(size: 15, weight: .semibold))
        if let node = document.flow[id] {
          Text(document.subtitle(of: node, side)).font(.system(size: 13)).foregroundStyle(Look.ink2)
            .lineLimit(1)
        }
        Spacer()
        ResultFormat(test: test)
        Button("Done", action: close).buttonStyle(MainButtonStyle())
          .keyboardShortcut(.cancelAction)
      }
      if let node = document.flow[id] {
        if test.format == .image {
          ResultBody(document: document, node: node, side: side, format: .image, isLarge: true)
            .frame(height: 500)
          ResultBody(document: document, node: node, side: side, format: .table)
            .frame(height: 170)
        } else {
          ResultBody(document: document, node: node, side: side).frame(height: 682)
        }
      }
      TimeSlider(test: test)
    }
    .padding(20)
    .frame(width: 1000)
    .foregroundStyle(Look.ink)
    .background(Look.panel)
  }
}
