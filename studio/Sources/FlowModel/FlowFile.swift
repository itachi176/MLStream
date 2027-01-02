import Foundation

/// The file of a flow, as we have last seen it.
public struct FlowFile: Sendable, Equatable {
  public let url: URL
  private let data: Data
  /// The flow in it. Nodes without a place have one here.
  public let flow: Flow

  public enum SaveProblem: Error, Equatable, Sendable {
    /// Another program has changed the file.
    case changed
    case failed(String)
  }

  public init(reading url: URL) throws(Flow.Problem) {
    let data: Data
    do { data = try Data(contentsOf: url) } catch {
      throw .unreadable(error.localizedDescription, line: nil)
    }
    guard let text = String(data: data, encoding: .utf8) else {
      throw .unreadable("this is not a text file", line: nil)
    }
    var flow = try Flow(text: text)
    flow.placeNewNodes()
    self.init(url: url, data: data, flow: flow)
  }

  private init(url: URL, data: Data, flow: Flow) {
    self.url = url
    self.data = data
    self.flow = flow
  }

  /// A new file, or one that is replaced without a question: the user has just
  /// been asked by the save panel.
  public static func create(_ flow: Flow, at url: URL) throws(SaveProblem) -> FlowFile {
    try write(flow, Data(flow.text.utf8), to: url)
  }

  /// Without changes the file stays as it is, to the last byte.
  public func save(_ new: Flow, evenIfChanged: Bool = false) throws(SaveProblem) -> FlowFile {
    if isChangedOutside && !evenIfChanged { throw .changed }
    return try Self.write(new, new == flow ? data : Data(new.text.utf8), to: url)
  }

  private static func write(_ flow: Flow, _ data: Data, to url: URL) throws(SaveProblem) -> FlowFile {
    do { try data.write(to: url, options: .atomic) } catch {
      throw .failed(error.localizedDescription)
    }
    return FlowFile(url: url, data: data, flow: flow)
  }

  /// A file that is gone counts as unchanged: saving brings it back.
  public var isChangedOutside: Bool {
    guard let now = try? Data(contentsOf: url) else { return false }
    return now != data
  }
}
