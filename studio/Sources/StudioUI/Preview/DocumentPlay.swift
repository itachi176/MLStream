import FlowEngine
import FlowModel
import Foundation

/// Running the flow as it will be used, and changing it while it runs.
extension FlowDocument {
  var canPlay: Bool { !flow.nodes.isEmpty && !play.isRunning }

  /// Something must be repaired before it can run.
  var isWrong: Bool { report.issues.contains { !$0.isWarning } }

  /// The node whose pictures are shown.
  var screenNode: Node? { flow.nodes.first { !$0.isOff && catalog[$0.type]?.isScreen == true } }

  var outputNodes: [Node] {
    flow.inOrder.compactMap { flow[$0] }.filter { node in
      guard !node.isOff, let type = catalog[node.type] else { return false }
      return type.isOutput && !type.isScreen
    }
  }

  /// `trusting`: the user has allowed the code.
  func startPlay(trusting: Bool = false) {
    guard canPlay else { return }
    isPreview = true
    let saving = finishTyping()
    endTyping()
    play.begin()
    play.reading = Task {
      await saving?.value
      await settle()
      let (flow, folder) = (flow, folder)
      guard !isWrong, play.state == .starting,
        mayRun(flow, trusting: trusting, again: { self.startPlay(trusting: true) })
      else { return play.cancel() }
      let player = engine.play(flow, folder: folder, on: play.screen)
      play.play(flow, in: folder, with: player)
      for await event in player.events {
        play.take(event)
        if event == .started { tellPlay() }
      }
    }
  }

  func stopPlay() {
    guard play.isRunning else { return }
    play.willStop()
    let player = play.player
    Task { await player?.stop() }
  }

  /// With all changes.
  func restartPlay() {
    stopPlay()
    let old = play.reading
    Task {
      await old?.value
      startPlay()
    }
  }

  // MARK: Changes while it runs

  /// Gives the engine what is new, one node after the other, until both have
  /// the same. A slider that moves fast skips steps.
  func tellPlay() {
    guard play.state == .running, play.telling == nil else { return }
    play.telling = Task {
      while play.state == .running, let player = play.player, let next = nextChange() {
        let (node, settings, asked) = (next.node, next.settings, flow)
        let answer = await player.set(node.id, settings)
        switch answer {
        case .used, .later:
          play.told(node.settings, of: node.id)
          play.refused = nil
          play.needsRestart = answer == .later
        case .refused:
          if play.refused?.flow != asked { play.refused = (asked, []) }
          play.refused?.nodes.insert(node.id)
        }
      }
      play.telling = nil
    }
  }

  /// nil: nothing that can be used now.
  private func nextChange() -> (node: Node, settings: JSONObject)? {
    guard let told = play.told else { return nil }
    if flow.worksLike(told) { return nil }
    var same = told
    for node in flow.nodes { same[node.id]?.settings = node.settings }
    guard flow.worksLike(same), play.folder == folder, isTrusted(flow) else {
      play.needsRestart = true
      return nil
    }
    let refused = play.refused?.flow == flow ? play.refused!.nodes : []
    for node in flow.nodes where !refused.contains(node.id) {
      guard let old = told[node.id]?.settings, old != node.settings else { continue }
      var change = JSONObject()
      for key in Set(old.keys + node.settings.keys) where old[key] != node.settings[key] {
        change[key] = node.settings[key] ?? .null
      }
      return (node, change)
    }
    // one at a time they do not fit, all together they do; with an error in
    // the flow that one comes first
    play.needsRestart = play.needsRestart || (isChecked && !isWrong)
    return nil
  }

  // MARK: Show

  /// Behind all nodes that work on the images.
  func addShow() {
    guard let show = catalog.nodes.first(where: \.isScreen) else { return }
    let all = flow.inOrder.compactMap { flow[$0] }.filter {
      !$0.isOff && catalog[$0.type]?.isOutput != true
    }
    // not in one way of an If, when there is another place
    let last = all.last { catalog[$0.type]?.ports.isEmpty == true } ?? all.last
    guard let last else { return }
    edit("Add \(show.title)") {
      _ = $0.add(show.type, after: WireEnd(last.id, port: catalog[last.type]?.firstPort))
    }
  }
}
