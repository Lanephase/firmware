import Foundation
import CryptoKit

// Use the app's actual simulation, including its route interpolation and event windows.
let root = URL(fileURLWithPath: CommandLine.arguments[1])
let output = URL(fileURLWithPath: CommandLine.arguments[2])
let seed = try JSONDecoder().decode(DemoCapture.self, from: Data(contentsOf: root))
precondition(seed.routes.isValid(for: seed.stations))
let simulation = HannoverSimulation(seed: seed)
let reports = Array(Set((0..<900).flatMap {
    simulation.stations(at: $0).map { $0.report.rawValue }
})).sorted()
let catalog = try JSONSerialization.data(withJSONObject: [
    "stations": seed.stations.map { ["id": $0.id, "source": $0.sourceID, "messages": $0.messages,
        "signalGroup": $0.signalGroup ?? ""] as [String: Any] },
    "reports": reports
], options: [.sortedKeys])
let digest = SHA256.hash(data: catalog)
let key = Curve25519.Signing.PrivateKey()
var stream = Data()
precondition(HannoverSimulation.duration == 900)
for second in 0..<900 {
    let stations = simulation.stations(at: second)
    var record = Data("LP-TEST1".utf8)
    record.append(contentsOf: digest)
    record.append(contentsOf: [UInt8(second >> 8), UInt8(second & 255), UInt8(stations.count)])
    for s in stations {
        record.append(UInt8(seed.stations.firstIndex(where: { $0.id == s.id })!))
        record.append(UInt8(reports.firstIndex(of: s.report.rawValue)!))
        record.append(UInt8(s.phase?.remaining ?? 0))
        record.append(UInt8(s.phase?.duration ?? 0))
        record.append(UInt8(s.speedKPH ?? 255))
        for value in [s.latitude, s.longitude] {
            withUnsafeBytes(of: Int32((value * 1e7).rounded()).bigEndian) { record.append(contentsOf: $0) }
        }
    }
    precondition(record.count <= 448)
    record.append(Data(count: 448 - record.count))
    let signature = try key.signature(for: record)
    precondition(key.publicKey.isValidSignature(signature, for: record))
    stream.append(record)
    stream.append(signature)
}
try catalog.write(to: output.appendingPathComponent("catalog.json"))
try key.publicKey.rawRepresentation.write(to: output.appendingPathComponent("lab.pub"))
try stream.write(to: output.appendingPathComponent("hannover.bin"))
