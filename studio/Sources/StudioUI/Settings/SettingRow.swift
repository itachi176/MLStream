import FlowEngine
import FlowModel
import SwiftUI

/// One setting: its name and the editor that the catalog asks for.
struct SettingRow: View {
  let document: FlowDocument
  let node: Node
  let setting: Setting
  let isWrong: Bool
  let isShown: Bool
  @State private var isLarge = false
  @Environment(\.isNarrow) private var isNarrow

  var body: some View {
    layout {
      HStack(spacing: 8) {
        Text(setting.label)
          .font(.system(size: 13))
          .foregroundStyle(Look.ink2)
        if canBeLarge {
          Spacer()
          IconButton("Larger", symbol: "arrow.up.left.and.arrow.down.right") { isLarge = true }
        }
      }
      .frame(width: isTall ? nil : isNarrow ? 118 : 170, alignment: .leading)
      SettingEditor(document: document, node: node, setting: setting)
        .frame(maxWidth: .infinity, alignment: .leading)
        .frame(height: setting.editor == "code" ? 180 : nil)
        .accessibilityLabel(setting.label)
    }
    .padding(6)
    .background(isShown ? Look.soft : .clear, in: .rect(cornerRadius: 8))
    .overlay {
      if isWrong { RoundedRectangle(cornerRadius: 8).strokeBorder(Look.red.opacity(0.6)) }
    }
    .padding(-6)
    .sheet(isPresented: $isLarge) {
      LargeEditor(document: document, id: node.id, setting: setting) { isLarge = false }
    }
  }

  private var canBeLarge: Bool {
    ["code", "line", "area", "box"].contains(setting.editor)
  }

  private var isTall: Bool {
    canBeLarge || ["files", "cameras", "rules", "outputs"].contains(setting.editor)
  }

  private var layout: AnyLayout {
    isTall
      ? AnyLayout(VStackLayout(alignment: .leading, spacing: 6))
      : AnyLayout(HStackLayout(alignment: .firstTextBaseline, spacing: 12))
  }
}

/// The same editor with more room.
private struct LargeEditor: View {
  let document: FlowDocument
  let id: String
  let setting: Setting
  let close: () -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      HStack {
        Text(setting.label).font(.system(size: 15, weight: .semibold))
        Spacer()
        Button("Done", action: close).buttonStyle(MainButtonStyle())
          .keyboardShortcut(.cancelAction)
      }
      if let node = document.flow[id] {
        SettingEditor(document: document, node: node, setting: setting, isLarge: true)
          .frame(height: setting.editor == "code" ? 520 : nil)
      }
    }
    .padding(20)
    .frame(width: 960)
    .foregroundStyle(Look.ink)
    .background(Look.panel)
  }
}
