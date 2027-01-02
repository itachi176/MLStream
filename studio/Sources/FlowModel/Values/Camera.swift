/// A camera in the list of a Source: an address, or
/// `{"url": "rtsp://...", "net": "tcp"}` with settings of its own.
public struct Camera: Sendable, Equatable {
  public var address: String
  /// For what is not in here the settings of the node are right.
  public var own: JSONObject

  public init(address: String, own: JSONObject = JSONObject()) {
    self.address = address
    self.own = own
  }

  /// What is no camera has no address, but keeps its number.
  init(_ json: JSONValue) {
    var object = json.objectValue ?? JSONObject()
    address = json.stringValue ?? object["url"]?.stringValue ?? ""
    object["url"] = nil
    own = object
  }

  public var json: JSONValue {
    own.isEmpty
      ? .string(address)
      : .object(JSONObject([("url", .string(address))] + own.pairs.map { ($0.key, $0.value) }))
  }
}

extension JSONValue {
  /// As the list of cameras of a Source. A text is a list of one.
  public var cameraList: [Camera] {
    arrayValue?.map(Camera.init) ?? (stringValue.map { $0.isEmpty ? [] : [Camera(address: $0)] } ?? [])
  }
}
