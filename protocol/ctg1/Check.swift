import Foundation

@main enum Check {
  static func main() throws {
    let records = try String(contentsOfFile: "vectors.hex", encoding: .utf8).split(separator: "\n")
    let headers = [
      CTG1.captureHeader, CTG1.submitHeader, CTG1.resultHeader, CTG1.enrollHeader,
      CTG1.enrolledHeader, CTG1.statisticsHeader, CTG1.updateHeader, CTG1.updatedHeader,
      CTG1.identityHeader, CTG1.identifiedHeader, CTG1.credentialHeader, CTG1.credentialsHeader,
      CTG1.discoverHeader, CTG1.capabilitiesHeader,
      CTG1.dccRequestHeader, CTG1.dccSnapshotHeader,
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
      if raw[5] == CTG1.dccRequest {
        precondition(raw.count == Int(CTG1.dccRequestHeader) + 4)
        precondition(Array(raw[8..<12]) == [42, 0, 0, 0])
        precondition(Array(raw[12..<16]) == [1, 0, 1, 0])
      }
      if raw[5] == CTG1.dccSnapshot {
        func littleEndian(_ index: Int, _ count: Int) -> UInt32 {
          raw[index..<(index + count)].reversed().reduce(0) { ($0 << 8) | UInt32($1) }
        }
        precondition(raw.count == Int(CTG1.dccSnapshotHeader) + 4)
        precondition(littleEndian(8, 4) == 42)
        precondition(littleEndian(12, 2) == UInt32(CTG1.dccMajor))
        precondition(littleEndian(14, 2) == UInt32(CTG1.dccMinor))
        precondition(littleEndian(16, 2) == UInt32(CTG1.dccSnapshotLength))
        precondition(raw[18] == UInt8(CTG1.dccStatusOk) && raw[19] == 0)
        precondition(littleEndian(20, 4) == 3000)
        precondition(Array(raw[24..<28]) == [1, 1, 0, 1])
        precondition(littleEndian(28, 4) == 7)
        precondition(littleEndian(32, 4) == 1000)
        precondition(littleEndian(36, 4) == 100_000)
        precondition(littleEndian(40, 4) == 62_500)
        precondition(littleEndian(44, 4) == 500_000)
        precondition(littleEndian(48, 4) == 600)
        precondition(littleEndian(60, 2) == 0 && littleEndian(62, 2) == 1)
        precondition(littleEndian(64, 2) == 1 && littleEndian(66, 2) == 0)
        precondition(littleEndian(68, 4) == 2 && littleEndian(72, 4) == 3)
        precondition(littleEndian(76, 4) == 4 && littleEndian(80, 4) == 5)
        precondition(littleEndian(84, 4) == 6)
        precondition(littleEndian(88, 4) == CTG1.dccMeasurementFlagRawCcaProbeEnabled)
      }
    }
  }
}
