import FlowEngine
import FlowModel
import SwiftUI

/// Addresses of cameras, each with a picture to see that it is right.
struct CamerasField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let addresses = setting.value(in: node).texts
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array((addresses.isEmpty ? [""] : addresses).enumerated()), id: \.offset) {
        i, address in
        CameraRow(
          document: document, address: address,
          isAsked: document.askedPassword.map { $0.node == node.id && $0.source == i } ?? false
        ) {
          texts.indices.contains(i) ? texts[i] : ""
        } change: { new in
          var all = texts.isEmpty ? [""] : texts
          // it is gone by now
          guard all.indices.contains(i) else { return }
          all[i] = new
          set(all, key: "\(i)")
        } remove: {
          var all = texts
          if all.indices.contains(i) { all.remove(at: i) }
          set(all)
        }
      }
      if !addresses.isEmpty {
        Button("Add a camera", systemImage: "plus") { set(addresses + ["rtsp://"]) }
          .buttonStyle(AddButtonStyle())
      }
    }
  }

  /// As they are in the flow by now.
  private var texts: [String] { document.flow[node.id].map { setting.value(in: $0).texts } ?? [] }

  private func set(_ addresses: [String], key: String? = nil) {
    let list = addresses == [""] ? [] : addresses
    document.set(
      setting, of: node.id, to: .array(list.map(JSONValue.string)), part: key)
  }
}
