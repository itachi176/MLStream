import FlowEngine
import FlowModel
import SwiftUI

/// Cameras: for each its address, a picture to see that it is right, and how to
/// connect to it, when that is not as for the others.
struct CamerasField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    let cameras = setting.value(in: node).cameraList
    let isOneOfMany = cameras.count > 1
    VStack(alignment: .leading, spacing: 6) {
      ForEach(Array((cameras.isEmpty ? [Camera(address: "")] : cameras).enumerated()), id: \.offset)
      { i, camera in
        VStack(alignment: .leading, spacing: 4) {
          CameraRow(
            document: document, address: camera.address,
            isAsked: document.askedPassword.map { $0.node == node.id && $0.source == i } ?? false
          ) {
            now.indices.contains(i) ? now[i].address : ""
          } change: { new in
            change(i, key: "\(i)") { $0.address = new }
          } remove: {
            var all = now
            if all.indices.contains(i) { all.remove(at: i) }
            set(all)
          }
          // one camera: the settings of the node are its own
          if isOneOfMany || !camera.own.isEmpty {
            CameraConnection(settings: connection, node: node, own: camera.own) { key, value in
              change(i, key: "\(i).\(key)") { $0.own[key] = value }
            }
            .id(camera.address)
          }
        }
        .padding(6)
        .background(Look.ground, in: .rect(cornerRadius: 8))
      }
      if !cameras.isEmpty {
        Button("Add a camera", systemImage: "plus") { set(cameras + [Camera(address: "rtsp://")]) }
          .buttonStyle(AddButtonStyle())
      }
    }
  }

  /// What a camera can have for itself.
  private var connection: [Setting] {
    document.catalog[node.type]?.companions(of: setting) ?? []
  }

  /// As they are in the flow by now.
  private var now: [Camera] {
    document.flow[node.id].map { setting.value(in: $0).cameraList } ?? []
  }

  private func change(_ i: Int, key: String, _ change: (inout Camera) -> Void) {
    var all = now.isEmpty ? [Camera(address: "")] : now
    // it is gone by now
    guard all.indices.contains(i) else { return }
    change(&all[i])
    set(all, key: key)
  }

  private func set(_ cameras: [Camera], key: String? = nil) {
    let list = cameras == [Camera(address: "")] ? [] : cameras
    document.set(setting, of: node.id, to: .array(list.map(\.json)), part: key)
  }
}
