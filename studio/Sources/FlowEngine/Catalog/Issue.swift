import FlowModel

/// Something that is wrong, and what can be done about it.
public struct Issue: Sendable, Equatable {
  public var code: String
  /// What is wrong here; the title for all of the same kind is in the catalog.
  public var text: String
  public var node: String?
  public var setting: String?
  public var isWarning: Bool
  /// Number of the video or camera.
  public var source: Int?
  public var fix: Fix?

  public init(
    code: String, text: String, node: String? = nil, setting: String? = nil,
    isWarning: Bool = false, source: Int? = nil, fix: Fix? = nil
  ) {
    self.code = code
    self.text = text
    self.node = node
    self.setting = setting
    self.isWarning = isWarning
    self.source = source
    self.fix = fix
  }
}
