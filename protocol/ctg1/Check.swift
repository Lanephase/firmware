import Foundation

@main enum Check {
  static func main() throws {
    let records = try String(contentsOfFile: "vectors.hex", encoding: .utf8).split(separator: "\n")
    let headers = [
      CTG1.captureHeader, CTG1.submitHeader, CTG1.resultHeader, CTG1.enrollHeader,
      CTG1.enrolledHeader, CTG1.statisticsHeader, CTG1.updateHeader, CTG1.updatedHeader,
      CTG1.identityHeader, CTG1.identifiedHeader, CTG1.credentialHeader, CTG1.credentialsHeader,
      CTG1.discoverHeader, CTG1.capabilitiesHeader,
    ]
    precondition(records.count == headers.count)
    for (index, var line) in records.enumerated() {
      var encoded = [UInt8]()
      while !line.isEmpty {
        encoded.append(UInt8(line.prefix(2), radix: 16)!)
        line = line.dropFirst(2)
      }
      precondition(encoded.removeLast() == 0)
      var raw = [UInt8]()
      while !encoded.isEmpty {
        let length = Int(encoded.removeFirst()) - 1
        raw += encoded.prefix(length)
        encoded.removeFirst(length)
        if length < 254 && !encoded.isEmpty { raw.append(0) }
      }
      precondition(
        raw.starts(
          with: Array("CTG1".utf8) + [CTG1.frame, UInt8(index + 1), UInt8(headers[index]), 0]))
      var crc = UInt32.max
      for byte in raw.dropLast(4) {
        crc ^= UInt32(byte)
        for _ in 0..<8 { crc = (crc >> 1) ^ (crc & 1 == 0 ? 0 : 0xedb8_8320) }
      }
      precondition(raw.suffix(4).reversed().reduce(UInt32(0)) { $0 << 8 | UInt32($1) } == ~crc)
      if raw[5] == CTG1.capabilities {
        guard case .ready(let caps) = ReceiverAccess.decode(raw) else { fatalError() }
        precondition(caps.permits(CTG1.featureLab) && !caps.permits(CTG1.featureOta))
        for n in 0..<raw.count {
          precondition(ReceiverAccess.decode(Array(raw.prefix(n))) == .invalid)
        }
        raw[14] = 3
        raw[19] = 128
        raw[23] = 128
        precondition(ReceiverAccess.decode(raw).capabilities?.permits(1 << 31) == false)
        raw[12] = 2
        precondition(ReceiverAccess.decode(raw) == .incompatible)
        raw[12] = 1
        raw[20] |= 16
        precondition(ReceiverAccess.decode(raw) == .invalid)
      }
    }
  }
}
