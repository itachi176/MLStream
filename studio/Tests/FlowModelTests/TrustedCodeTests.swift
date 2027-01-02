import Foundation
import Testing

@testable import FlowModel

@Suite struct TrustedCodeTests {
  private let folder = URL.temporaryDirectory.appending(path: "trust-\(UUID().uuidString)")

  @Test func keepsOnlyWhatIsInUse() {
    let first = TrustedCode(folder: folder)
    first.add("a = 1")
    first.add("a = 12")
    first.keep(["a = 12", "never allowed"])
    let second = TrustedCode(folder: folder)
    #expect(second.contains("a = 12"))
    #expect(!second.contains("a = 1") && !second.contains("never allowed"))
    #expect(!second.contains("a = 12 "))
  }

  @Test func aBrokenFileAsksAgain() throws {
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    try Data("nonsense".utf8).write(to: folder.appending(path: "trusted-code.json"))
    let codes = TrustedCode(folder: folder)
    #expect(!codes.contains("x"))
    codes.add("x")
    codes.keep(["x"])
    #expect(TrustedCode(folder: folder).contains("x"))
  }
}
