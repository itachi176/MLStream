import Foundation

/// rtsp://user:password@host:port/path, also when it is not a good URL: many
/// passwords have signs that an address may not have.
public struct CameraAddress: Sendable, Equatable {
  private let scheme: String
  public var user: String?
  public var password: String?
  /// With the port and the path.
  private let rest: String

  /// nil: no camera.
  public init?(_ text: String) {
    guard let colon = text.range(of: "://") else { return nil }
    scheme = String(text[..<colon.lowerBound])
    guard ["rtsp", "rtsps"].contains(scheme.lowercased()) else { return nil }
    let all = text[colon.upperBound...]
    guard let at = Self.at(all) else {
      rest = String(all)
      return
    }
    rest = String(all[all.index(after: at)...])
    let login = all[..<at]
    let parts = login.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
    user = Self.plain(parts[0])
    password = parts.count > 1 ? Self.plain(parts[1]) : nil
  }

  /// The "@" before the host. A password may have "@" and "/" too: then it is
  /// the first one with a host behind it that looks like one.
  private static func at(_ all: Substring) -> Substring.Index? {
    let end = all.firstIndex { "/?#".contains($0) } ?? all.endIndex
    let first = all[..<end].lastIndex(of: "@")
    // without a password it is plain
    guard let colon = all.firstIndex(of: ":"), colon < (first ?? end) else { return first }
    if first == nil, all.index(after: colon) < end,
      all[all.index(after: colon)..<end].allSatisfy(\.isNumber)
    {
      return nil  // a port
    }
    let signs = all.indices.filter { all[$0] == "@" }
    return signs.first { looksLikeHost(all[all.index(after: $0)...]) } ?? first ?? signs.last
  }

  private static func looksLikeHost(_ text: Substring) -> Bool {
    let name = text.prefix { !"/?#".contains($0) }
    return !name.contains("@")
      && (name.hasPrefix("[") || name.contains(".") || name.hasPrefix("localhost")
        || name.split(separator: ":").dropFirst().first?.allSatisfy(\.isNumber) == true)
  }

  private static func plain(_ text: Substring) -> String {
    String(text).removingPercentEncoding ?? String(text)
  }

  /// Without the port.
  public var host: String {
    let end = rest.firstIndex { "/?#".contains($0) } ?? rest.endIndex
    let name = rest[..<end]
    if name.hasPrefix("["), let close = name.firstIndex(of: "]") { return String(name[...close]) }
    return String(name.prefix { $0 != ":" })
  }

  /// As in the file: never with the password.
  public var text: String {
    let name = user.map { $0.addingPercentEncoding(withAllowedCharacters: .urlUserAllowed) ?? $0 }
    return "\(scheme)://\(name.map { $0 + "@" } ?? "")\(rest)"
  }

  /// Where its password is kept; nil: it has no name.
  public var login: CameraLogin? {
    guard let user, !user.isEmpty, !host.isEmpty else { return nil }
    return CameraLogin(user: user, host: host)
  }
}

/// A name at a camera.
public struct CameraLogin: Sendable, Hashable {
  public let user: String
  public let host: String

  public init(user: String, host: String) {
    self.user = user
    self.host = host
  }
}

extension JSONValue {
  /// All cameras in it, wherever they are.
  public var cameras: [CameraAddress] {
    switch self {
    case .string(let text): CameraAddress(text).map { [$0] } ?? []
    case .array(let list): list.flatMap(\.cameras)
    case .object(let object): object.pairs.flatMap(\.value.cameras)
    default: []
    }
  }
}
