import CMLFlow
import CoreGraphics
import FlowModel
import Foundation
import Synchronization

/// Pictures of videos and cameras, from a mlstream-host that stays for the next
/// one: starting it takes longer than a picture.
actor StillMaker {
  /// What has come for a question, from threads of their own.
  private final class Inbox: Sendable {
    let pictures = Mutex<[UInt64: PictureReceiver.Picture]>([:])
    let issues = Mutex<[Int: Issue]>([:])
  }

  private struct Host {
    let process: HostProcess
    let receiver: PictureReceiver
    let inbox: Inbox
  }

  private let passwords: any PasswordStore
  private var host: Host?
  /// One after the other: the host does one thing at a time.
  private var last: Task<Void, Never>?

  init(passwords: any PasswordStore) { self.passwords = passwords }

  func still(of video: Video, at second: Double) async throws(StillProblem) -> Still {
    let before = last
    let work = Task { () -> Result<Still, StillProblem> in
      await before?.value
      if Task.isCancelled { return .failure(.host(.silent)) }
      do throws(StillProblem) {
        return .success(try await make(video, second))
      } catch {
        return .failure(error)
      }
    }
    last = Task { _ = await work.value }
    return try await work.value.get()
  }

  private func make(_ video: Video, _ second: Double) async throws(StillProblem) -> Still {
    var command = JSONObject([("do", "probe")])
    switch video {
    case .file(let url):
      command["file"] = .string(
        url.isFileURL ? url.path(percentEncoded: false) : url.absoluteString)
      command["at"] = .number(second)
    case .camera(let address): command["camera"] = .string(address)
    }
    let (host, n, answer): (Host, Int, JSONObject)
    do throws(HostProblem) {
      host = try await ready()
      await host.process.tell(passwords, for: .object(command))
      (n, answer) = try await host.process.ask(command, within: .seconds(30))
    } catch {
      self.host = nil
      throw .host(error)
    }
    let issue = host.inbox.issues.withLock { $0.removeValue(forKey: n) }
    if answer["is"]?.stringValue == "error" {
      // the video is shorter than that
      if issue?.code == "test-range", second > 0 { return try await make(video, 0) }
      throw .issue(issue ?? Issue(code: "failed", text: answer["text"]?.stringValue ?? ""))
    }
    guard let picture = await picture(n, in: host.inbox), let image = picture.image else {
      throw .host(.silent)
    }
    let length = answer["length"]?.doubleValue ?? 0
    return Still(
      image: image,
      size: CGSize(
        width: answer["width"]?.doubleValue ?? Double(image.width),
        height: answer["height"]?.doubleValue ?? Double(image.height)),
      length: length > 0 ? length : nil)
  }

  private func ready() async throws(HostProblem) -> Host {
    if let host, await host.process.ended == nil { return host }
    let inbox = Inbox()
    let receiver = try PictureReceiver { picture in
      inbox.pictures.withLock { $0[picture.about.run] = picture }
    }
    let process = try HostProcess(try HostFiles.find(), pictures: receiver.name) { event in
      guard event["is"]?.stringValue == "issue", let run = event["run"]?.doubleValue,
        let issue = Issue(event)
      else { return }
      // the first one says why, also when it is a warning: a camera that does
      // not answer. Only an error is more.
      inbox.issues.withLock {
        if let old = $0[Int(run)], !old.isWarning || issue.isWarning { return }
        $0[Int(run)] = issue
      }
    }
    let new = Host(process: process, receiver: receiver, inbox: inbox)
    host = new
    return new
  }

  /// It takes another way than the answer and may come a little later.
  private func picture(_ n: Int, in inbox: Inbox) async -> PictureReceiver.Picture? {
    for _ in 0..<200 {
      if let picture = inbox.pictures.withLock({ $0.removeValue(forKey: UInt64(n)) }) {
        return picture
      }
      try? await Task.sleep(for: .milliseconds(10))
    }
    return nil
  }
}

extension Issue {
  /// As mlstream-host writes it.
  init?(_ o: JSONObject) {
    guard let code = o["code"]?.stringValue else { return nil }
    self.init(
      code: code, text: o["text"]?.stringValue ?? "", node: o["node"]?.stringValue,
      setting: o["setting"]?.stringValue, isWarning: o["warning"]?.boolValue ?? false,
      source: o["source"]?.doubleValue.map { Int($0) }, fix: o["fix"].flatMap(Fix.init))
  }
}
