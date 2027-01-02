import Foundation

/// Where mlstream-host and the plugins are: inside the app, else next to the
/// library in the build folder.
struct HostFiles: Sendable {
  let program: URL
  let environment: [String: String]

  static func find() throws(HostProblem) -> HostFiles {
    let files = FileManager.default
    let app = Bundle.main.bundleURL.appending(path: "Contents")
    var places = [
      (app.appending(path: "Helpers/mlstream-host"), app.appending(path: "Resources/plugins"))
    ]
    if let build = AppFiles.buildFolder {
      places.append(
        (build.appending(path: "tools/mlstream-host"), build.appending(path: "plugins/mlstream")))
    }
    for (program, plugins) in places
    where files.isExecutableFile(atPath: program.path(percentEncoded: false)) {
      var environment = ProcessInfo.processInfo.environment
      let old = environment["GST_PLUGIN_PATH"].map { ":" + $0 } ?? ""
      environment["GST_PLUGIN_PATH"] = plugins.path(percentEncoded: false) + old
      return HostFiles(program: program, environment: environment)
    }
    throw .missing(places.last?.0.path(percentEncoded: false) ?? "")
  }
}
