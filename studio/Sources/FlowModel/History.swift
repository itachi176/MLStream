/// Undo and redo: whole flows, they are small.
public struct History: Sendable {
  private struct Step {
    let name: String
    let key: String?
    let flow: Flow
  }

  private var undos: [Step] = []
  private var redos: [Step] = []
  private static let most = 200

  public init() {}

  public var undoName: String? { undos.last?.name }
  public var redoName: String? { redos.last?.name }

  /// Before a change. Changes one after the other with the same key are one
  /// step: letters typed into one field.
  public mutating func record(_ flow: Flow, name: String, key: String? = nil) {
    redos = []
    if let key, undos.last?.key == key { return }
    undos.append(Step(name: name, key: key, flow: flow))
    if undos.count > Self.most { undos.removeFirst() }
  }

  /// The next change is a step of its own.
  public mutating func endTyping() {
    guard let last = undos.popLast() else { return }
    undos.append(Step(name: last.name, key: nil, flow: last.flow))
  }

  public mutating func undo(_ now: Flow) -> Flow? { Self.step(from: &undos, to: &redos, now) }
  public mutating func redo(_ now: Flow) -> Flow? { Self.step(from: &redos, to: &undos, now) }

  private static func step(from: inout [Step], to: inout [Step], _ now: Flow) -> Flow? {
    guard let step = from.popLast() else { return nil }
    to.append(Step(name: step.name, key: nil, flow: now))
    return step.flow
  }
}
