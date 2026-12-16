"""Memory-only ASN.1 regression test. No frames, clock synchronization or radio I/O."""
import json
import sys
from collections import Counter
from pathlib import Path
from pycrate_asn1dir.ITS import DENM_PDU_Descriptions, MAPEM_PDU_Descriptions, SPATEM_PDU_Descriptions

counts = Counter()


def check(schema, value):
    schema.set_val(value)
    encoded = schema.to_uper()
    schema.from_uper(encoded)
    if schema.to_uper() != encoded:
        raise ValueError(schema._name)
    counts[schema._name] += 1
    return schema.get_val()


def lane(incoming, group):
    # Abstract test intersection at the origin. No real road geometry.
    attributes = dict(directionalUse=(2 if incoming else 1, 2),
                      sharedWith=(0, 10), laneType=("vehicle", (0, 8)))
    nodes = [dict(delta=("node-XY1", dict(x=0, y=y)))
             for y in ([-10, -20] if incoming else [10, 20])]
    item = dict(laneID=1 if incoming else 2, laneAttributes=attributes, nodeList=("nodes", nodes))
    if incoming:
        item["connectsTo"] = [dict(connectingLane=dict(lane=2), signalGroup=group)]
    return item


def exercise(rows):
    assert len(rows) == 900
    active = {}
    links = {}
    # Use an arbitrary test epoch, unset location and an isolated association model.
    for tick, (signals, _, mask) in enumerate(rows + rows[:1]):
        for index, (group, state, left) in enumerate(signals, 1):
            ref = dict(id=index, region=0)
            if tick % 10 == 0:
                geometry = dict(id=ref, revision=1, refPoint={"lat": 0, "long": 0},
                                laneSet=[lane(True, group), lane(False, group)])
                decoded = check(MAPEM_PDU_Descriptions.MAPEM, dict(
                    header=dict(protocolVersion=2, messageID=5, stationID=0),
                    map=dict(msgIssueRevision=1, intersections=[geometry])))
                links[index] = decoded["map"]["intersections"][0]["laneSet"][0]["connectsTo"][0]["signalGroup"]
            phase = {3: "stop-And-Remain", 4: "pre-Movement", 5: "permissive-Movement-Allowed",
                     7: "permissive-clearance"}[state]
            event = dict(eventState=phase, timing=dict(minEndTime=(tick+left)*10))
            movement = {"signalGroup": group, "state-time-speed": [event]}
            intersection = dict(id=ref, revision=1, status=(0, 16), states=[movement])
            decoded = check(SPATEM_PDU_Descriptions.SPATEM, dict(
                header=dict(protocolVersion=2, messageID=4, stationID=0),
                spat=dict(intersections=[intersection])))
            value = decoded["spat"]["intersections"][0]["states"][0]
            assert value["signalGroup"] == links[index] and value["state-time-speed"][0] == event
        for index in range(5):
            present = bool(mask & (1 << index))
            if present == (index in active):
                continue
            if present:
                active[index] = (tick, tick * 5 + index)
            start, number = active[index]
            management = dict(actionID=dict(originatingStationID=0, sequenceNumber=number),
                              detectionTime=start*1000, referenceTime=tick*1000, stationType=0,
                              eventPosition=dict(latitude=900000001, longitude=1800000001,
                                  positionConfidenceEllipse=dict(semiMajorConfidence=4095,
                                      semiMinorConfidence=4095, semiMajorOrientation=3601),
                                  altitude=dict(altitudeValue=800001, altitudeConfidence="unavailable")))
            if not present:
                management["termination"] = "isCancellation"
                del active[index]
            decoded = check(DENM_PDU_Descriptions.DENM, dict(
                header=dict(protocolVersion=2, messageID=1, stationID=0),
                denm=dict(management=management)))
            value = decoded["denm"]["management"]
            assert value["actionID"] == management["actionID"]
            assert ("termination" in value) != present
    assert len(active) == 1
    print(dict(counts))


if __name__ == "__main__":
    lines = Path(sys.argv[1]).read_text().splitlines()[1:]
    exercise([json.loads(s.rstrip(",").replace("{", "[").replace("}", "]")) for s in lines])
