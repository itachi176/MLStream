// The first program of the app. MLStreamStudio needs GStreamer, and without it
// macOS ends it before it can say a word. So this one looks first.
import AppKit

let contents = Bundle.main.bundleURL.appending(path: "Contents")
let engine = contents.appending(path: "Frameworks/libmlstreamflow.0.dylib")

if dlopen(engine.path(percentEncoded: false), RTLD_LAZY | RTLD_LOCAL) != nil {
  let studio = contents.appending(path: "MacOS/MLStreamStudio").path(percentEncoded: false)
  // in place of this one: the same process goes on as MLStreamStudio
  var arguments = ([studio] + CommandLine.arguments.dropFirst()).map { strdup($0) } + [nil]
  execv(studio, &arguments)
  sayWhatIsMissing("MLStreamStudio: \(String(cString: strerror(errno)))")
} else {
  sayWhatIsMissing(dlerror().map { String(cString: $0) } ?? "")
}

/// `detail`: the words of the system, for somebody who helps.
@MainActor func sayWhatIsMissing(_ detail: String) {
  let isThere = FileManager.default.fileExists(atPath: "/opt/homebrew/opt/gstreamer/lib")
  let command = "brew \(isThere ? "reinstall" : "install") gstreamer"
  FileHandle.standardError.write(Data("[gstreamer-missing] \(detail)\n".utf8))

  let app = NSApplication.shared
  app.setActivationPolicy(.regular)
  app.activate()
  while true {
    let alert = NSAlert()
    alert.messageText =
      isThere ? "GStreamer does not work any more" : "GStreamer is not on this Mac"
    alert.informativeText = """
      MLStream Studio reads videos and cameras with it. Type this in Terminal, then start \
      MLStream Studio again:

      \(command)

      If Terminal does not know brew, install Homebrew first. The web page brew.sh shows how.
      """
    alert.addButton(withTitle: "Copy and Open Terminal")
    alert.addButton(withTitle: "Quit")
    alert.addButton(withTitle: "Copy Details")
    let answer = alert.runModal()
    if answer == .alertSecondButtonReturn { break }
    NSPasteboard.general.clearContents()
    let isDetail = answer == .alertThirdButtonReturn
    NSPasteboard.general.setString(
      isDetail ? "[gstreamer-missing] \(detail)" : command, forType: .string)
    if isDetail { continue }
    if let terminal = NSWorkspace.shared.urlForApplication(
      withBundleIdentifier: "com.apple.Terminal")
    {
      NSWorkspace.shared.open(terminal)
    }
    break
  }
}
