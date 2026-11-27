"""Validate robot-published MQTT payloads captured with `mosquitto_sub -v`
against contracts/mqtt (same approach as contracts/tools/validate.py).

Every line is "<topic> <payload>". state/desired lines are skipped (the
test harness publishes those, including deliberately invalid ones).
Fails if any payload is invalid, a topic is outside the robot's ACL, or
a required payload kind never appeared.

Usage:  python -I validate_capture.py <contracts_dir> <capture_file>
"""
import json
import pathlib
import re
import sys

from jsonschema import Draft202012Validator
from referencing import Registry, Resource

TOPIC = re.compile(r"^turret/([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})/(.+)$")
SCHEMA_FOR = {
    "state/reported": "state-reported",
    "telemetry": "telemetry",
    "status": "status",
    "evt/fire": "evt-fire",
    "evt/alert": "evt-alert",
}
REQUIRED = [
    "status ONLINE", "status OFFLINE (LWT)", "status OFFLINE (clean)", "state/reported",
    "telemetry", "evt/fire FIRED", "evt/fire REFUSED", "evt/alert",
]


def kind(sub, p):
    if sub == "status":
        if p["state"] == "ONLINE":
            return "status ONLINE"
        return "status OFFLINE (clean)" if "ts_ms" in p else "status OFFLINE (LWT)"
    if sub == "evt/fire":
        return "evt/fire " + p["result"]
    return sub


def main(contracts, capture):
    mqtt = contracts / "mqtt"
    schemas = {p.name.split(".")[0]: json.loads(p.read_text(encoding="utf-8")) for p in mqtt.glob("*.schema.json")}
    registry = Registry().with_resources((s["$id"], Resource.from_contents(s)) for s in schemas.values())
    validators = {
        n: Draft202012Validator(s, registry=registry, format_checker=Draft202012Validator.FORMAT_CHECKER)
        for n, s in schemas.items()
    }

    failures, counts, robots = 0, {}, set()
    for n, line in enumerate(capture.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        topic, _, raw = line.partition(" ")
        m = TOPIC.match(topic)
        if not m:
            print(f"FAIL line {n}: unexpected topic {topic}")
            failures += 1
            continue
        robot, sub = m.groups()
        if sub == "state/desired":
            continue
        if sub not in SCHEMA_FOR:
            print(f"FAIL line {n}: robot published outside its contract: {topic}")
            failures += 1
            continue
        try:
            payload = json.loads(raw)
        except json.JSONDecodeError as e:
            print(f"FAIL line {n}: {topic}: not JSON ({e})")
            failures += 1
            continue
        errors = list(validators[SCHEMA_FOR[sub]].iter_errors(payload))
        if errors:
            print(f"FAIL line {n}: {topic}: {errors[0].message}\n     {raw}")
            failures += 1
            continue
        robots.add(robot)
        k = kind(sub, payload)
        counts[k] = counts.get(k, 0) + 1

    for k in REQUIRED:
        print(f"{'ok  ' if counts.get(k) else 'FAIL'} {k}: {counts.get(k, 0)} valid payload(s)")
        failures += 0 if counts.get(k) else 1
    print(f"robots seen: {len(robots)}")
    print("CAPTURE OK" if failures == 0 else f"{failures} FAILURE(S)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])))
