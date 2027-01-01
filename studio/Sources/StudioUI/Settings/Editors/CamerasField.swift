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
        CameraRow(stills: document.stills, address: address) { new in
          var all = addresses.isEmpty ? [""] : addresses
          all[i] = new
          set(all, key: "\(i)")
        } remove: {
          var all = addresses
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

  private func set(_ addresses: [String], key: String? = nil) {
    let list = addresses == [""] ? [] : addresses
    document.set(
      setting, of: node.id, to: .array(list.map(JSONValue.string)), part: key)
  }
}

private struct CameraRow: View {
  let stills: Stills
  let address: String
  let change: (String) -> Void
  let remove: () -> Void
  /// Only this address was asked for.
  @State private var tried: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 6) {
        TextField(
          "rtsp://192.168.1.20/stream", text: Binding(get: { address }, set: { change($0) })
        )
        .textFieldStyle(.roundedBorder)
        .autocorrectionDisabled()
        Button("Try it") {
          tried = address
          Task { await stills.load(.camera(address), again: true) }
        }
        .buttonStyle(SmallButtonStyle())
        .disabled(!address.contains("://") || address.hasSuffix("://"))
        IconButton("Remove", symbol: "xmark", action: remove)
      }
      if hasPassword {
        Text(
          "This password is saved in the file of the flow. Everybody who has the file can read it."
        )
        .font(.system(size: 12))
        .foregroundStyle(Look.orange)
        .fixedSize(horizontal: false, vertical: true)
      }
      if tried == address, let state = stills[.camera(address), 0] { result(state) }
    }
    .padding(6)
    .background(Look.ground, in: .rect(cornerRadius: 8))
  }

  private var hasPassword: Bool { URL(string: address)?.password() != nil }

  @ViewBuilder private func result(_ state: Stills.State) -> some View {
    switch state {
    case .loading:
      HStack(spacing: 8) {
        ProgressView().controlSize(.small)
        Text("Waiting for a picture").font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
    case .ready(let still):
      HStack(spacing: 10) {
        Image(decorative: still.image, scale: 1).resizable().scaledToFit()
          .frame(height: 72)
          .clipShape(.rect(cornerRadius: 6))
        Text("It works: \(Int(still.size.width)) × \(Int(still.size.height))")
          .font(.system(size: 12))
          .foregroundStyle(Look.green)
      }
    case .failed(let title, let detail):
      VStack(alignment: .leading, spacing: 2) {
        Text(title).font(.system(size: 12, weight: .semibold)).foregroundStyle(Look.red)
        Text(detail).font(.system(size: 12)).foregroundStyle(Look.ink2)
      }
      .fixedSize(horizontal: false, vertical: true)
    }
  }
}
