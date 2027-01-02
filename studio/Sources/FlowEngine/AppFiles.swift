import FlowModel
import Foundation

/// The parts of the app that are not in its program.
public enum AppFiles {
  /// The sample flows: in the app, else in the folder that it is built from.
  public static var examples: URL? {
    let inApp = Bundle.main.resourceURL?.appending(path: "Examples")
    let inSource = buildFolder?.deletingLastPathComponent()
      .appending(path: "studio/App/Examples")
    return [inApp, inSource].compactMap(\.self).first {
      FileManager.default.fileExists(atPath: $0.path(percentEncoded: false))
    }
  }

  /// Where flows are saved if the user does not say another place. It is made
  /// now: macOS asks about the Documents folder when somebody saves, not before.
  public static var flows: URL? {
    let folder = URL.documentsDirectory.appending(path: "MLStream")
    do { try Folders.make(folder.path(percentEncoded: false)) } catch { return nil }
    return folder
  }

  /// Where flows look for models, before the engine is asked for the first time.
  /// An app that was made in a source folder also knows the models there.
  public static func setModelPath() {
    guard getenv("MLSTREAM_MODEL_PATH") == nil,
      let made = Bundle.main.object(forInfoDictionaryKey: "MLStreamModels") as? String
    else { return }
    let own = URL.applicationSupportDirectory.appending(path: "MLStream/models")
    setenv("MLSTREAM_MODEL_PATH", "\(own.path(percentEncoded: false)):\(made)", 1)
  }

  /// The one with libs/, plugins/ and tools/, if the app is not complete.
  static var buildFolder: URL? {
    library?.deletingLastPathComponent().deletingLastPathComponent()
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
