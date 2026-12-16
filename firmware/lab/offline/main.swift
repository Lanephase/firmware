import Foundation

// Compile with the actual Lanephase simulation and intersection models.
// This is an in-process test oracle. No radio frames or network transport.
let seed = try JSONDecoder().decode(DemoCapture.self, from: Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1])))
let model = HannoverSimulation(seed: seed)
precondition(seed.routes.isValid(for: seed.stations) && HannoverSimulation.duration == 900)
let junctions = seed.stations.filter { $0.messages.contains("MAPEM") }
let events = seed.stations.filter { $0.messages.contains("DENM") }
precondition(junctions.count == 6 && events.count == 5)
var rows = ["/* Synthetic model snapshots; no network encoding. */"]
let phases: [Station.Report: Int] = [.red: 3, .redAmber: 4, .signalReported: 5, .amber: 7]
var changes = 0
var last = [String: Int]()
for t in 0..<900 {
    let stations = model.stations(at: t)
    var fields = [String]()
    for (i, ref) in junctions.enumerated() {
        let s = stations.first { $0.id == ref.id }!
        let group = Int(s.signalGroup!)!
        let phase = s.phase!
        let state = phases[s.report]!
        // One fictional straight movement for association testing, never a surveyed lane.
        let map = IntersectionData(region: 0, id: i + 1, revision: 1,
            latitude: s.latitude, longitude: s.longitude, lanes: [
                .init(id: 1, direction: 2, type: 0, connections: [
                    .init(target: 2, group: group, remote: false, restricted: false)]),
                .init(id: 2, direction: 1, type: 0, connections: [])])
        let spat = IntersectionData(region: 0, id: i + 1, revision: 1, status: 0, movements: [
            .init(group: group, events: [.init(state: state, minimumEnd: (t + phase.remaining) * 10, maximumEnd: nil)])])
        precondition(map.movement(from: 1, to: 2, in: spat)?.events.first?.state == state)
        precondition(map.movement(from: 2, to: 1, in: spat) == nil)
        if let prior = last[s.id], prior != state { changes += 1 }
        last[s.id] = state
        fields.append("{\(group),\(state),\(phase.remaining)}")
    }
    let mask = events.enumerated().reduce(0) { bits, pair in
        stations.contains(where: { $0.id == pair.element.id }) ? bits | (1 << pair.offset) : bits
    }
    let mobile = stations.filter { $0.speedKPH != nil }
    precondition(mobile.count == 6)
    let positions = mobile.map {
        "{\(Int(($0.latitude * 1e7).rounded())),\(Int(($0.longitude * 1e7).rounded())),\($0.speedKPH!),\($0.report == .bicycle ? 1 : 0)}"
    }
    rows.append("{{\(fields.joined(separator: ","))},{\(positions.joined(separator: ","))},\(mask)},")
}
try rows.joined(separator: "\n").write(toFile: CommandLine.arguments[2], atomically: true, encoding: .utf8)
print("Validated 5400 signal associations; \(changes) phase changes excluding wrap.")
print(junctions.map(\.id), events.map(\.id))
