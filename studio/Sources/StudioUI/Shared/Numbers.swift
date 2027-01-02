import Foundation

/// Numbers with a point in all countries: the texts of the app are English, and
/// tables, JSON and settings have a point too.
extension Double {
  func plain(_ digits: Int) -> String {
    formatted(
      .number.precision(.fractionLength(digits)).grouping(.never).locale(.init(identifier: "en_US"))
    )
  }

  /// "2", "2.5"
  var short: String {
    formatted(
      .number.precision(.fractionLength(0...1)).grouping(.never).locale(.init(identifier: "en_US")))
  }
}
