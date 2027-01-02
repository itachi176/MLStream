import FlowEngine
import FlowModel
import Foundation
import Observation

/// An open flow: what is in it, what is chosen, what is wrong with it.
@MainActor @Observable
public final class FlowDocument: Identifiable {
  public nonisolated let id = UUID()
  public let catalog: Catalog
  @ObservationIgnored let engine: any Engine
  @ObservationIgnored let trusted: TrustedCode
  /// A new flow or a copy of a sample as it was given to the user.
  @ObservationIgnored private let begin: Flow?

  public private(set) var flow: Flow
  /// nil: never saved
  public internal(set) var file: FlowFile?
  public private(set) var history = History()
  public private(set) var report = FlowReport()
  /// False until the engine has seen the newest changes.
  public private(set) var isChecked = false

  /// Chosen nodes, or one wire.
  public var selection: Set<String> = [] {
    didSet {
      if !selection.isEmpty { selectedWire = nil }
      if isPanelOpen, selection != oldValue { seen.formUnion(oldValue) }
    }
  }
  public var selectedWire: Wire?
  /// The panel of the chosen node is open.
  public var isPanelOpen = false {
    didSet { if oldValue && !isPanelOpen { seen.formUnion(selection) } }
  }
  /// A setting that an issue leads to.
  public var shownSetting: String?
  /// A short note on the canvas, such as why a wire was refused.
  public var note: String?
  /// For the alert.
  public var problem: AppIssue?
  /// Other nodes still use the old name of a value.
  public internal(set) var renaming: Renaming?
  /// Pictures of the videos and cameras.
  let stills: Stills

  let test = TestRun()
  let play = PlayRun()
  /// Preview is open, not Build.
  public var isPreview = false {
    didSet { if isPreview != oldValue { isPanelOpen = false } }
  }
  let passwords: CameraPasswords
  /// Takes what is in a field that waits for its end. The task: a password is
  /// being saved.
  @ObservationIgnored var finishTyping: () -> Task<Void, Never>? = { nil }
  /// The camera whose password somebody is about to enter.
  var askedPassword: (node: String, source: Int)?
  /// What to do outside of the app to solve an issue.
  var guide: ShownGuide?
  /// Nodes whose settings were open and are not any more: a step of a sample
  /// flow that asks to look at them is done.
  private(set) var seen: Set<String> = []
  /// Code that nobody here has allowed yet, and what was about to be done.
  var codeQuestion: CodeQuestion.Ask?

  let canvas = CanvasState()
  @ObservationIgnored private var check: Task<Void, Never>?
  @ObservationIgnored var onChange: () -> Void = {}
  /// A test begins: its pictures need room.
  @ObservationIgnored var onTest: () -> Void = {}

  /// `isNew`: nobody has done anything with `flow` yet.
  public init(
    flow: Flow, file: FlowFile? = nil, isNew: Bool = false, catalog: Catalog,
    engine: any Engine, trusted: TrustedCode = TrustedCode()
  ) {
    var flow = flow
    flow.placeNewNodes()
    self.trusted = trusted
    self.flow = flow
    begin = isNew ? flow : nil
    self.file = file
    self.catalog = catalog
    self.engine = engine
    stills = Stills(engine: engine, catalog: catalog)
    passwords = CameraPasswords(store: engine.passwords)
    canvas.hasSteps = flow.guide != nil
    look()
  }

  // MARK: Names

  public var title: String { flow.title(in: file?.url) }

  /// Also when there is nothing to lose.
  public var isSaved: Bool { file.map { $0.flow == flow } ?? isUntouched }

  /// Nothing has been done with it yet.
  public var isUntouched: Bool { file == nil && (flow.nodes.isEmpty || flow == begin) }

  /// Where the paths in the flow begin.
  public var folder: URL {
    file?.url.deletingLastPathComponent() ?? URL.homeDirectory
  }

  public func title(of id: String) -> String {
    guard let node = flow[id] else { return id }
    return catalog[node.type]?.title ?? node.type
  }

  /// The one chosen node.
  public var selected: Node? { selection.count == 1 ? selection.first.flatMap { flow[$0] } : nil }

  // MARK: Changes

  /// The only way to change the flow: each change can be undone. Changes with
  /// the same key, one after the other, are one step.
  public func edit(_ name: String, key: String? = nil, _ change: (inout Flow) -> Void) {
    var new = flow
    change(&new)
    guard new != flow else { return }
    history.record(flow, name: name, key: key)
    take(new)
  }

  public func undo() {
    guard let old = history.undo(flow) else { return }
    take(old)
  }

  public func redo() {
    guard let new = history.redo(flow) else { return }
    take(new)
  }

  public func endTyping() { history.endTyping() }

  private func take(_ new: Flow) {
    flow = new
    canvas.hasSteps = flow.guide != nil
    note = nil
    renaming = nil
    let ids = Set(flow.nodes.map(\.id))
    if !selection.isSubset(of: ids) { selection.formIntersection(ids) }
    if let wire = selectedWire, !flow.wires.contains(wire) { selectedWire = nil }
    if let tested = test.tested { test.isOld = !flow.worksLike(tested) }
    look()
    onChange()
    tellPlay()
  }

  // MARK: Issues

  /// Ask the engine what is wrong. Also after files may have come or gone.
  public func look() {
    isChecked = false
    check?.cancel()
    check = Task { [engine, flow, folder] in
      let report = await engine.look(at: flow, folder: folder)
      guard !Task.isCancelled else { return }
      if report != self.report { self.report = report }
      isChecked = true
      if play.refused != nil { tellPlay() }
    }
  }

  /// For tests: wait for the engine.
  public func settle() async { await check?.value }

  /// Also what the last test ran into, until the flow is changed, and the
  /// running flow.
  public var issues: [Issue] {
    var all = report.issues
    let isSame = play.isRunning || play.told.map(flow.worksLike) == true
    for issue in (test.isOld ? [] : test.issues) + (isSame ? play.problems.map(\.issue) : [])
    where !all.contains(where: { $0.code == issue.code && $0.node == issue.node && $0.source == issue.source }) {
      all.append(issue)
    }
    return all
  }

  public func issues(of id: String) -> [Issue] { issues.filter { $0.node == id } }
}
