import FlowModel
import Foundation
import Security

/// In the keychain of the user, one for each name at a camera.
public struct KeychainPasswords: PasswordStore {
  public init() {}

  private func query(_ login: CameraLogin) -> [CFString: Any] {
    [
      kSecClass: kSecClassInternetPassword,
      kSecAttrProtocol: kSecAttrProtocolRTSP,
      kSecAttrServer: login.host,
      kSecAttrAccount: login.user,
    ]
  }

  public func password(for login: CameraLogin) throws(PasswordProblem) -> String? {
    var query = query(login)
    query[kSecReturnData] = true
    var found: CFTypeRef?
    let status = SecItemCopyMatching(query as CFDictionary, &found)
    if status == errSecItemNotFound { return nil }
    try check(status)
    return (found as? Data).flatMap { String(data: $0, encoding: .utf8) }
  }

  public func set(_ password: String?, for login: CameraLogin) throws(PasswordProblem) {
    let query = query(login)
    guard let password else {
      let status = SecItemDelete(query as CFDictionary)
      if status != errSecItemNotFound { try check(status) }
      return
    }
    let data = [kSecValueData: Data(password.utf8)]
    var status = SecItemUpdate(query as CFDictionary, data as CFDictionary)
    if status == errSecItemNotFound {
      var new = query
      new[kSecValueData] = Data(password.utf8)
      new[kSecAttrLabel] = "MLStream Studio: \(login.user)@\(login.host)"
      status = SecItemAdd(new as CFDictionary, nil)
    }
    try check(status)
  }

  private func check(_ status: OSStatus) throws(PasswordProblem) {
    guard status != errSecSuccess else { return }
    throw PasswordProblem(
      text: SecCopyErrorMessageString(status, nil) as String? ?? "error \(status)")
  }
}
