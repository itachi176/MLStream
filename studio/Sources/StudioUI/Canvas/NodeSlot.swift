import FlowModel
import SwiftUI

/// A node in its place. Only this is done again while the node moves.
struct NodeSlot: View {
  let document: FlowDocument
  let node: Node
  let place: CGPoint

  var body: some View {
    let canvas = document.canvas
    let isMoving = canvas.moving.contains(node.id)
    let delta = isMoving ? canvas.delta : .zero
    let zoom = canvas.sharpZoom
    NodeView(document: document, node: node)
      .offset(x: (place.x + delta.width) * zoom, y: (place.y + delta.height) * zoom)
      .zIndex(isMoving ? 2 : document.selection.contains(node.id) ? 1 : 0)
  }
}

/// The card, its dots, and what the pointer can do to them.
private struct NodeView: View {
  let document: FlowDocument
  let node: Node

  var body: some View {
    let canvas = document.canvas
    let isMoving = canvas.moving.contains(node.id)
    let isSelected = document.selection.contains(node.id)
    let type = document.catalog[node.type]
    let zoom = canvas.sharpZoom

    let isPassedBy = !document.test.isOld && document.test.isPassedBy(node.id)
    NodeCard(
      type: type, title: type?.title ?? node.type,
      line: isPassedBy ? "Not this time" : type?.summary(of: node) ?? "Unknown node",
      state: state, isOff: node.isOff, isSelected: isSelected, isPassedBy: isPassedBy, zoom: zoom
    )
    .contentShape(.rect)
    .gesture(press)
    .overlay(alignment: .leading) {
      if type?.group != "Source" {
        InputDot(isTarget: canvas.pendingTarget == node.id, zoom: zoom)
          .offset(x: -InputDot.size / 2 * zoom)
      }
    }
    .overlay(alignment: .trailing) {
      if type?.isOutput != true {
        OutputDots(
          document: document, id: node.id, ports: type?.ports ?? [],
          isSelected: isSelected && !isMoving && document.selection.count == 1, zoom: zoom)
      }
    }
    .contextMenu { NodeMenu(document: document, ids: isSelected ? document.selection : [node.id]) }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel(spoken)
    .accessibilityIdentifier("node.\(node.id)")
    .accessibilityAddTraits(isSelected ? [.isButton, .isSelected] : .isButton)
    .accessibilityAction { document.choose(node.id) }
    .accessibilityAction(named: "Add a node after this one") { document.openPicker(after: node.id) }
    .accessibilityAction(named: "Delete") {
      document.selection = [node.id]
      document.deleteSelection()
    }
  }

  private var state: NodeCard.State {
    let issues = document.issues(of: node.id)
    if issues.contains(where: { !$0.isWarning }) { return .wrong }
    if !issues.isEmpty { return .warning }
    return .fine
  }

  private var spoken: String {
    let type = document.catalog[node.type]
    let issues = document.issues(of: node.id).map(\.text)
    return
      ([type?.title ?? node.type, type?.summary(of: node) ?? ""]
      + (node.isOff ? ["switched off"] : []) + issues).joined(separator: ", ")
  }

  /// Pressing chooses, dragging moves all chosen nodes.
  private var press: some Gesture {
    DragGesture(minimumDistance: 0, coordinateSpace: .named(FlowCanvas.space))
      .onChanged { value in
        let canvas = document.canvas
        if canvas.moving.isEmpty {
          guard
            value.translation == .zero
              || hypot(value.translation.width, value.translation.height) > 3
          else { return }
          if value.translation == .zero { return pressed() }
        }
        if !document.selection.contains(node.id) { document.selection = [node.id] }
        canvas.move(document.selection, by: value.translation)
        if document.selection.count == 1 {
          let geometry = CanvasGeometry(
            flow: document.flow, catalog: document.catalog, moving: canvas.moving,
            delta: canvas.delta)
          let wire = geometry.wireUnder(node.id)
          if canvas.wireUnderNode != wire { canvas.wireUnderNode = wire }
        }
      }
      .onEnded { _ in
        let canvas = document.canvas
        if canvas.moving.isEmpty { return released() }
        let (ids, wire) = (canvas.moving, canvas.wireUnderNode)
        let way = canvas.endMove()
        document.move(ids, by: way, into: wire)
      }
  }

  private var adds: Bool { !NSEvent.modifierFlags.isDisjoint(with: [.command, .shift]) }

  private func pressed() {
    document.canvas.picker = nil
    if adds {
      document.selection.formSymmetricDifference([node.id])
    } else if !document.selection.contains(node.id) {
      document.selection = [node.id]
    }
    document.shownSetting = nil
  }

  private func released() {
    if !adds { document.choose(node.id) }
  }
}
