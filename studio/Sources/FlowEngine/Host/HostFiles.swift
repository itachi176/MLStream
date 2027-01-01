import CMLFlow
import Foundation

/// Where mlstream-host and the plugins are: inside the app, else next to the
/// library in the build folder.
struct HostFiles: Sendable {
  let program: URL
  let environment: [String: String]

  static func find() throws(HostProblem) -> HostFiles {
    let files = FileManager.default
    let inApp = Bundle.main.bundleURL.appending(path: "Contents/MacOS/mlstream-host")
    var places = [(inApp, Bundle.main.bundleURL.appending(path: "Contents/PlugIns/mlstream"))]
    if let libs = library?.deletingLastPathComponent() {
      let build = libs.deletingLastPathComponent()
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

  /// The file that libmlstreamflow was loaded from.
  private static var library: URL? {
    var info = Dl_info()
    guard let symbol = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "ml_flow_catalog"),
      dladdr(symbol, &info) != 0, let name = info.dli_fname
    else { return nil }
    return URL(filePath: String(cString: name)).resolvingSymlinksInPath()
  }
}
