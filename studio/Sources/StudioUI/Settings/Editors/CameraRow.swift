import FlowEngine
import FlowModel
import SwiftUI

/// Address, name and password of a camera. The password never comes into the
/// flow: what is typed is looked at only when the field is left.
struct CameraRow: View {
  let document: FlowDocument
  let address: String
  /// Its password is asked for.
  let isAsked: Bool
  /// As it is in the flow by now: this view may be old.
  let now: () -> String
  let change: (String) -> Void
  let remove: () -> Void

  @State private var typed: String?
  @State private var name: String?
  @State private var password = ""
  /// Only this address was asked for.
  @State private var tried: String?
  /// One after the other: a picture needs the password that was just typed.
  @State private var keeping: Task<Void, Never>?
  @FocusState private var focus: Field?

  private enum Field { case address, name, password }

  var body: some View {
    let camera = CameraAddress(address)
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 6) {
        TextField(
          "rtsp://192.168.1.20/stream", text: Binding(get: { typed ?? address }) { typed = $0 }
        )
        .focused($focus, equals: .address)
        .accessibilityIdentifier("camera.address")
        Button("Try it") { Task { await tryIt() } }
          .buttonStyle(SmallButtonStyle())
          .disabled(CameraAddress(typed ?? address)?.host.isEmpty != false)
        IconButton("Remove", symbol: "xmark") {
          (typed, name, password) = (nil, nil, "")
          remove()
        }
      }
      if camera?.password != nil {
        inFile
      } else if camera?.host.isEmpty == false {
        HStack(spacing: 6) {
          TextField(
            "Name, if it has one", text: Binding(get: { name ?? camera?.user ?? "" }) { name = $0 }
          )
          .focused($focus, equals: .name)
          .accessibilityIdentifier("camera.name")
          SecureField(
            document.passwords.has(camera?.login) ? "Password is saved" : "Password",
            text: $password
          )
          .focused($focus, equals: .password)
          .disabled((name ?? camera?.user ?? "").isEmpty)
          .accessibilityIdentifier("camera.password")
          .help("Kept in the keychain of this Mac, not in the file of the flow")
        }
      }
      if let tried, tried == address, let state = document.stills[.camera(address), 0] {
        result(state)
      }
    }
    .textFieldStyle(.roundedBorder)
    .autocorrectionDisabled()
    .onSubmit { keep() }
    .onChange(of: focus) { old, _ in if old != nil { keep() } }
    .onChange(of: isAsked, initial: true) { _, isAsked in
      if isAsked { focus = (camera?.user ?? "").isEmpty ? .name : .password }
    }
    .onDisappear { keep() }
    // Save and Run come with a key too, while the field is still open
    .onChange(of: [typed, name, password]) {
      document.finishTyping = {
        keep()
        return keeping
      }
    }
    .task(id: camera?.login) { await document.passwords.look(for: camera?.login) }
    .padding(6)
    .background(Look.ground, in: .rect(cornerRadius: 8))
  }

  /// A file from somewhere else. Nothing is changed without a click.
  private var inFile: some View {
    HStack(alignment: .firstTextBaseline, spacing: 8) {
      Text("The password is in the file of the flow. Everybody who has the file can read it.")
        .font(.system(size: 12))
        .foregroundStyle(Look.orange)
        .fixedSize(horizontal: false, vertical: true)
      Spacer(minLength: 0)
      Button("Move to Keychain") {
        typed = address
        keep()
      }
        .buttonStyle(SmallButtonStyle())
    }
  }

  // MARK: What was typed

  private func keep() {
    let (address, name) = (typed, name)
    var secret = password
    (typed, self.name, password) = (nil, nil, "")
    if let text = address?.trimmingCharacters(in: .whitespacesAndNewlines) {
      // an address with a password is split
      if var camera = CameraAddress(text), let inside = camera.password {
        camera.password = nil
        if !inside.isEmpty { secret = inside }
        change(camera.text)
      } else if text != now() {
        change(text)
      }
    }
    if let name, var camera = CameraAddress(now()), camera.password == nil {
      camera.user = name.isEmpty ? nil : name
      if camera.text != now() { change(camera.text) }
    }
    guard !secret.isEmpty else { return }
    guard let login = CameraAddress(now())?.login else {
      password = secret
      return
    }
    let before = keeping
    keeping = Task {
      await before?.value
      // when the keychain does not take it, it waits in its field
      if await !document.keep(secret, for: login) { password = secret }
    }
  }

  private func tryIt() async {
    keep()
    await keeping?.value
    tried = now()
    await document.stills.load(.camera(now()), again: true)
  }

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
