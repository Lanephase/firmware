// CTG1 discovery policy. Input is a decoded, CRC-checked reply with a matched transaction ID.
enum ReceiverAccess: Equatable, Sendable {
  case legacy, invalid, incompatible
  case ready(ReceiverCapabilities)

  var capabilities: ReceiverCapabilities? {
    guard case .ready(let value) = self else { return nil }
    return value
  }

  static func decode(_ raw: [UInt8]) -> Self {
    guard raw.count == Int(CTG1.capabilitiesHeader) + 4 else { return .invalid }
    func field(_ index: Int, _ length: Int = 4) -> UInt32 {
      raw[index..<(index + length)].reversed().reduce(0) { ($0 << 8) | UInt32($1) }
    }
    guard field(CTG1.offsetMajor, 2) == CTG1.major else { return .incompatible }
    let compiled = field(CTG1.offsetCompiled)
    let allowed = field(CTG1.offsetAllowed)
    let profile = raw[CTG1.offsetProfile]
    let packet = Int(field(CTG1.offsetPacket, 2))
    let chunk = Int(field(CTG1.offsetChunk, 2))
    let ota = compiled & CTG1.featureOta != 0
    guard profile <= 2, raw[37..<40].allSatisfy({ $0 == 0 }), allowed & ~compiled == 0,
      (512...4096).contains(packet),
      profile == 0 || compiled & CTG1.featureCertificates == 0,
      ota ? (profile != 0 && (1...CTG1.maxChunk).contains(chunk)) : chunk == 0
    else { return .invalid }
    return .ready(
      ReceiverCapabilities(
        minor: UInt16(field(CTG1.offsetMinor, 2)), profile: profile, allowed: allowed,
        packet: packet, chunk: chunk, slot: field(CTG1.offsetSlot), layout: field(CTG1.offsetLayout)
      ))
  }
}

struct ReceiverCapabilities: Equatable, Sendable {
  let minor: UInt16
  let profile: UInt8
  let allowed: UInt32
  let packet, chunk: Int
  let slot, layout: UInt32

  var capacity: UInt32? {
    switch (layout, slot) {
    case (CTG1.layout4, CTG1.slot4): 4 << 20
    case (CTG1.layout8, CTG1.slot8): 8 << 20
    case (CTG1.layout16, CTG1.slot16): 16 << 20
    default: nil
    }
  }

  func permits(_ feature: UInt32) -> Bool {
    guard allowed & feature == feature else { return false }
    switch feature {
    case CTG1.featureCapture, CTG1.featureStatistics, CTG1.featureDisplay: return true
    case CTG1.featureOta:
      return capacity != nil && profile != 0 && (1...CTG1.maxChunk).contains(chunk)
    case CTG1.featureCertificates: return capacity != nil && profile == 0
    case CTG1.featureLab: return capacity != nil
    default: return false
    }
  }
}
