import FlowEngine
import FlowModel
import SwiftUI

/// How to connect to one of several cameras. What is empty is as for all of
/// them, and says how that is.
struct CameraConnection: View {
  let settings: [Setting]
  let node: Node
  let own: JSONObject
  /// nil: as for all cameras.
  let change: (String, JSONValue?) -> Void
  @State private var isOpen = false
  @Environment(\.isNarrow) private var isNarrow

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      Button {
        isOpen.toggle()
      } label: {
        Label(title, systemImage: isOpen ? "chevron.down" : "chevron.right")
          .font(.system(size: 12, weight: .medium))
          .lineLimit(1)
      }
      .buttonStyle(QuietButtonStyle())
      .accessibilityIdentifier("camera.connection")
      if isOpen {
        VStack(alignment: .leading, spacing: 8) {
          ForEach(settings) { setting in
            HStack(alignment: .firstTextBaseline, spacing: 12) {
              Text(setting.label)
                .font(.system(size: 12))
                .foregroundStyle(Look.ink2)
                .frame(width: isNarrow ? 104 : 156, alignment: .leading)
              editor(setting)
            }
          }
        }
        .padding(.leading, 8)
        .padding(.bottom, 4)
      }
    }
  }

  /// Which they are, also when it is closed.
  private var title: String {
    let said = settings.compactMap { setting in own[setting.key].map(setting.say) }
    return said.isEmpty
      ? "Same connection for all cameras" : "Own connection: " + said.joined(separator: ", ")
  }

  @ViewBuilder private func editor(_ setting: Setting) -> some View {
    let all = setting.say(setting.value(in: node))
    switch setting.kind {
    case .pick(let options):
      PickField(
        name: setting.label,
        choices: [Choice("", "as for all: \(all)")] + options.map { Choice($0.value, $0.label) },
        later: Set(options.filter { !$0.isReady }.map(\.value)),
        selection: Binding(get: { own[setting.key]?.stringValue ?? "" }) {
          change(setting.key, $0.isEmpty ? nil : .string($0))
        })
    case .number(let min, let max, _, let unit):
      NumberField(
        value: own[setting.key]?.doubleValue, range: min...max, unit: unit,
        placeholder: setting.value(in: node).text
      ) {
        change(setting.key, $0.map(JSONValue.number))
      }
    case .on, .text, .json:
      ValueField(setting: setting, value: own[setting.key] ?? setting.value(in: node)) {
        change(setting.key, $0)
      }
    }
  }
}

extension Setting {
  /// A value in a few words.
  fileprivate func say(_ value: JSONValue) -> String {
    switch kind {
    case .pick(let options):
      options.first { .string($0.value) == value }?.label ?? value.stringValue ?? value.text
    case .number(_, _, _, let unit): value.text + (unit.map { " \($0)" } ?? "")
    case .on, .text, .json: value.stringValue ?? value.text
    }
  }
}
