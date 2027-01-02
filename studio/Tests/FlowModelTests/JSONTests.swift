import FlowModel
import Testing

@Suite struct JSONTests {
  @Test func keepsOrderAndNumbers() throws {
    let text = #"{"b": 0.50, "a": [1, -2e3, "x\"\n\u00e9\ud83d\ude00"], "c": {}, "d": null}"#
    let value = try JSONValue(parsing: text)
    #expect(value.text == #"{"b": 0.50, "a": [1, -2e3, "x\"\né😀"], "c": {}, "d": null}"#)
    #expect(try JSONValue(parsing: value.pretty()) == value)
    #expect(try JSONValue(parsing: #"{"d": null, "c": {}, "b": 0.5, "a": [1, -2000, "x\"\né😀"]}"#) == value)
  }

  @Test(arguments: [
    ("{\n\"a\": 1\n\"b\": 2}", 3), ("{\"a\": \n\n tru}", 3), ("[1, 2", 1), ("", 1),
    ("{\"a\": \"b\n\"}", 1), ("[01x]", 1), ("{} x", 1), ("{a: 1}", 1), ("[\"\\q\"]", 1),
  ])
  func saysTheLine(text: String, line: Int) {
    #expect { try JSONValue(parsing: text) } throws: { ($0 as? JSONError)?.line == line }
  }

  @Test func deepIsNoCrash() {
    #expect(throws: JSONError.self) {
      try JSONValue(parsing: String(repeating: "[", count: 100_000))
    }
  }

  @Test func prettyIsShort() {
    let value: JSONValue = ["a": [1, 2], "b": "x"]
    #expect(value.pretty() == "{\n  \"a\": [1, 2],\n  \"b\": \"x\"\n}")
  }
}
