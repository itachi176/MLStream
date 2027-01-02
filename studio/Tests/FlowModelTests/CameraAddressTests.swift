import Testing

@testable import FlowModel

@Suite struct CameraAddressTests {
  struct Case: Sendable {
    let text: String
    var user: String?
    var password: String?
    var host = "10.0.0.5"
    /// Without the password.
    let kept: String
  }

  static let cases: [Case] = [
    Case(text: "rtsp://10.0.0.5/a", kept: "rtsp://10.0.0.5/a"),
    Case(
      text: "rtsp://me@10.0.0.5:554/a?b=c@d", user: "me", kept: "rtsp://me@10.0.0.5:554/a?b=c@d"),
    Case(
      text: "rtsp://me:pw@10.0.0.5:554/a", user: "me", password: "pw",
      kept: "rtsp://me@10.0.0.5:554/a"),
    // signs that should be written in another way, as people type them
    Case(
      text: "rtsp://me:p@ss@10.0.0.5/a", user: "me", password: "p@ss", kept: "rtsp://me@10.0.0.5/a"),
    Case(
      text: "rtsp://me:a/b#c@10.0.0.5/a", user: "me", password: "a/b#c",
      kept: "rtsp://me@10.0.0.5/a"),
    Case(
      text: "rtsp://me:p@ss/1@10.0.0.5:554/a", user: "me", password: "p@ss/1",
      kept: "rtsp://me@10.0.0.5:554/a"),
    Case(
      text: "rtsp://me:pw@nas/a@b", user: "me", password: "pw", host: "nas",
      kept: "rtsp://me@nas/a@b"),
    Case(
      text: "rtsp://me:a%2Fb@10.0.0.5/a", user: "me", password: "a/b", kept: "rtsp://me@10.0.0.5/a"),
    Case(text: "rtsp://me:@10.0.0.5/a", user: "me", password: "", kept: "rtsp://me@10.0.0.5/a"),
    Case(
      text: "rtsps://me:x:y@[fe80::1]:322/a", user: "me", password: "x:y", host: "[fe80::1]",
      kept: "rtsps://me@[fe80::1]:322/a"),
    Case(text: "rtsp://10.0.0.5:554/a@b", kept: "rtsp://10.0.0.5:554/a@b"),
  ]

  @Test(arguments: cases) func reads(_ each: Case) {
    let address = CameraAddress(each.text)
    #expect(address?.user == each.user)
    #expect(address?.password == each.password)
    #expect(address?.host == each.host)
    #expect(address?.text == each.kept)
  }

  @Test func onlyCameras() {
    #expect(CameraAddress("http://me:pw@a/b") == nil)
    #expect(CameraAddress("a.mp4") == nil)
    let value = JSONValue.array([.string("rtsp://a@b/c"), .number(3), .string("rtsp://d/e")])
    #expect(value.cameras.map(\.host) == ["b", "d"])
    #expect(value.cameras.first?.login == CameraLogin(user: "a", host: "b"))
    #expect(value.cameras.last?.login == nil)
  }

  @Test func someHaveTheirOwnSettings() {
    let value: JSONValue = ["rtsp://a/b", ["url": "rtsp://me@c/d", "net": "tcp", "late": 500]]
    var list = value.cameraList
    #expect(list.map(\.address) == ["rtsp://a/b", "rtsp://me@c/d"])
    #expect(list[0].own.isEmpty && list[1].own == JSONObject([("net", "tcp"), ("late", 500)]))
    #expect(JSONValue.array(list.map(\.json)) == value)
    #expect(value.cameras.map(\.host) == ["a", "c"])
    // as before when nothing is left
    list[1].own = JSONObject()
    #expect(list[1].json == "rtsp://me@c/d")
    #expect(JSONValue.string("rtsp://a/b").cameraList == [Camera(address: "rtsp://a/b")])
    #expect(JSONValue.string("").cameraList.isEmpty && JSONValue.null.cameraList.isEmpty)
    #expect(JSONValue.array([3, "rtsp://a/b"]).cameraList.map(\.address) == ["", "rtsp://a/b"])
  }
}
