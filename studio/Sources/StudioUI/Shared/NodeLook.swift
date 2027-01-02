import FlowEngine
import SwiftUI

/// Symbol and colour of a node. One that we do not know gets those of its
/// group, so new nodes of the engine need no change here.
struct NodeLook {
  let symbol: String
  let color: Color

  private static let grey = Color(hex: 0x565E69)
  private static let blue = Color(hex: 0x2479E0)
  private static let orange = Color(hex: 0xD65A17)
  private static let green = Color(hex: 0x008A6E)
  private static let violet = Color(hex: 0x6A4CE2)

  private static let known: [String: NodeLook] = [
    "source": NodeLook(symbol: "video", color: grey),
    "detect": NodeLook(symbol: "viewfinder", color: blue),
    "classify": NodeLook(symbol: "tag", color: blue),
    "readtext": NodeLook(symbol: "text.viewfinder", color: green),
    "track": NodeLook(
      symbol: "point.bottomleft.forward.to.point.topright.scurvepath", color: orange),
    "crop": NodeLook(symbol: "crop", color: grey),
    "zone": NodeLook(symbol: "pentagon", color: violet),
    "line": NodeLook(symbol: "line.diagonal", color: violet),
    "count": NodeLook(symbol: "number", color: violet),
    "best": NodeLook(symbol: "star", color: violet),
    "filter": NodeLook(symbol: "line.3.horizontal.decrease", color: grey),
    "if": NodeLook(symbol: "arrow.triangle.branch", color: grey),
    "python": NodeLook(symbol: "chevron.left.forwardslash.chevron.right", color: grey),
    "show": NodeLook(symbol: "display", color: grey),
    "save": NodeLook(symbol: "square.and.arrow.down", color: grey),
    "send": NodeLook(symbol: "paperplane", color: grey),
  ]

  private static let groups: [String: NodeLook] = [
    "Source": NodeLook(symbol: "video", color: grey),
    "Model": NodeLook(symbol: "cube", color: blue),
    "Rule": NodeLook(symbol: "diamond", color: violet),
    "Image": NodeLook(symbol: "photo", color: grey),
    "Code": NodeLook(symbol: "chevron.left.forwardslash.chevron.right", color: grey),
    "Output": NodeLook(symbol: "arrow.right.to.line", color: grey),
  ]

  static func group(_ name: String) -> NodeLook {
    groups[name] ?? NodeLook(symbol: "square.dashed", color: grey)
  }

  static func of(_ type: NodeType?) -> NodeLook {
    guard let type else { return NodeLook(symbol: "questionmark", color: grey) }
    return known[type.type] ?? group(type.group)
  }
}

/// The small coloured square with the symbol.
struct NodeTile: View {
  let look: NodeLook
  var size: CGFloat = 32

  var body: some View {
    Image(systemName: look.symbol)
      .font(.system(size: size * 0.46, weight: .medium))
      .foregroundStyle(look.color)
      .frame(width: size, height: size)
      .background(look.color.opacity(0.11), in: .rect(cornerRadius: size * 0.25))
      .accessibilityHidden(true)
  }
}
