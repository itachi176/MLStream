import CoreGraphics

/// Lines and areas: {"*": [[0.1, 0.5], [0.9, 0.5]], "2": ...}, points from 0 to
/// 1 for all videos or for one.
public struct Places: Sendable, Equatable {
  private static let all = "*"
  private var json: JSONObject

  /// null: there is none yet. nil: something else than places.
  public init?(_ value: JSONValue) {
    if value == .null {
      json = JSONObject()
    } else if let o = value.objectValue, o.pairs.allSatisfy({ Self.points($0.value) != nil }) {
      json = o
    } else {
      return nil
    }
  }

  public var value: JSONValue { json.isEmpty ? .null : .object(json) }

  /// Of this video, or those for all. nil: it has none.
  public func points(of source: Int) -> [CGPoint]? {
    (json[String(source)] ?? json[Self.all]).flatMap(Self.points)
  }

  public func hasOwn(_ source: Int) -> Bool { json[String(source)] != nil }

  /// For this video if it has its own, else for all.
  public mutating func set(_ points: [CGPoint], of source: Int) {
    let isOwn = hasOwn(source) || (json[Self.all] == nil && !json.isEmpty)
    json[isOwn ? String(source) : Self.all] = Self.json(points)
  }

  /// A copy of its own, or back to the one for all.
  public mutating func setOwn(_ isOwn: Bool, _ source: Int) {
    if !isOwn {
      // the last one is for all then
      if json[Self.all] == nil { json[Self.all] = json[String(source)] }
      json[String(source)] = nil
    } else if let points = json[Self.all], !hasOwn(source) {
      json[String(source)] = points
    }
  }

  private static func points(_ value: JSONValue) -> [CGPoint]? {
    guard let list = value.arrayValue else { return nil }
    let points = list.compactMap { p -> CGPoint? in
      let xy = p.arrayValue?.compactMap(\.doubleValue) ?? []
      return xy.count == 2 ? CGPoint(x: xy[0], y: xy[1]) : nil
    }
    return points.count == list.count ? points : nil
  }

  /// A tenth of a pixel is enough.
  private static func json(_ points: [CGPoint]) -> JSONValue {
    let round = { (v: CGFloat) in
      JSONValue.number((Double(min(max(v, 0), 1)) * 10000).rounded() / 10000)
    }
    return .array(points.map { [round($0.x), round($0.y)] })
  }
}
