import FlowEngine
import FlowModel
import SwiftUI

/// The name of a value. Others that use the value can follow.
struct NameField: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting

  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      TextField("", text: name)
        .textFieldStyle(.roundedBorder)
        .frame(maxWidth: 220)
      if let renaming, !renaming.users.isEmpty {
        HStack(spacing: 8) {
          Text(
            "\(titles(renaming.users)) still \(renaming.users.count == 1 ? "uses" : "use") the old name."
          )
          .font(.system(size: 12))
          .foregroundStyle(Look.orange)
          .fixedSize(horizontal: false, vertical: true)
          Button("Change there too") { Task { await document.renameUsers() } }
            .buttonStyle(SmallButtonStyle())
        }
      }
    }
  }

  private var name: Binding<String> {
    Binding(get: { setting.value(in: node).stringValue ?? "" }) {
      document.rename(setting, of: node.id, to: $0)
    }
  }

  private var renaming: Renaming? {
    document.renaming.flatMap { $0.node == node.id && $0.setting == setting.key ? $0 : nil }
  }

  private func titles(_ ids: [String]) -> String {
    let names = ids.prefix(2).map { ValueChoices.title(of: $0, in: document) }
    return ids.count > 2
      ? "\(names[0]) and \(ids.count - 1) more" : names.joined(separator: " and ")
  }
}
