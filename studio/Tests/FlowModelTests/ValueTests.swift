import CoreGraphics
import FlowModel
import Testing

@Suite struct ValueTests {
  @Test func rulesKeepWhatTheyDoNotKnow() throws {
    let text =
      #"[{"op": ">=", "f": "score", "v": 0.50, "new": true}, {"f": "text", "op": "like", "v": "@@", "of": "parent"}]"#
    let json = try JSONValue(parsing: text)
    var rules = try #require(json.rules)
    #expect(JSONValue(rules).text == json.text)
    #expect(rules[1].isOfParent && !rules[0].isOfParent)
    rules[0].value = 0.7
    rules[1].isOfParent = false
    #expect(JSONValue(rules).arrayValue?[0].objectValue?["new"] == true)
    #expect(JSONValue(rules).arrayValue?[1].objectValue?["of"] == nil)
    #expect(JSONValue.string("x").rules == nil)
    #expect(JSONValue.array([1]).rules == nil)
  }

  @Test func placesForAllAndForOne() throws {
    var places = try #require(Places(["*": [[0, 0.5], [1, 0.5]]]))
    #expect(places.points(of: 3) == [CGPoint(x: 0, y: 0.5), CGPoint(x: 1, y: 0.5)])
    places.setOwn(true, 1)
    places.set([CGPoint(x: -2, y: 0.123456), CGPoint(x: 1, y: 1)], of: 1)
    #expect(places.points(of: 1) == [CGPoint(x: 0, y: 0.1235), CGPoint(x: 1, y: 1)])
    #expect(places.points(of: 0)?[0].y == 0.5)
    places.setOwn(false, 1)
    #expect(places.value == ["*": [[0, 0.5], [1, 0.5]]])
  }

  @Test func placesThatAreNotThere() throws {
    var places = try #require(Places(.null))
    #expect(places.points(of: 0) == nil && places.value == .null)
    places.set([.zero, CGPoint(x: 1, y: 1)], of: 0)
    #expect(places.value == ["*": [[0, 0], [1, 1]]])

    // only the second video has one
    var second = try #require(Places(["1": [[0, 0], [1, 1]]]))
    #expect(second.points(of: 0) == nil)
    second.set([.zero, .zero], of: 0)
    #expect(second.hasOwn(0) && second.hasOwn(1))
    second = try #require(Places(["1": [[0, 0], [1, 1]]]))
    second.setOwn(false, 1)
    #expect(second.value == ["*": [[0, 0], [1, 1]]])

    for bad: JSONValue in ["x", ["*": 3], ["*": [[1]]], ["*": [["a", 1]]]] {
      #expect(Places(bad) == nil)
    }
  }
}
