"""Validate the MobTurret contracts.

- every MQTT and RTC schema is a valid JSON Schema (draft 2020-12)
- every example in {mqtt,rtc}/examples/valid/ passes its schema
- every example in {mqtt,rtc}/examples/invalid/ fails its schema
- http/openapi.yaml is a valid OpenAPI 3.1 document (incl. $refs into mqtt/)

Example files are matched to schemas by filename prefix:
  state-desired.anything.json -> mqtt/state-desired.schema.json
  dc-fire.anything.json       -> rtc/dc-fire.schema.json  (same folder)

Usage:  python validate.py <contracts_dir>
Deps:   jsonschema, referencing, openapi-spec-validator, pyyaml
"""
import json
import pathlib
import sys

from jsonschema import Draft202012Validator
from referencing import Registry, Resource


def main(root: pathlib.Path) -> int:
    folders = ("mqtt", "rtc", "arena")
    schemas = {
        (f, p.name): json.loads(p.read_text(encoding="utf-8"))
        for f in folders
        for p in (root / f).glob("*.schema.json")
    }
    registry = Registry().with_resources(
        (s["$id"], Resource.from_contents(s)) for s in schemas.values()
    )
    failures = 0

    for _, schema in sorted(schemas.items()):
        Draft202012Validator.check_schema(schema)
    print(f"schemas ok: {len(schemas)}")

    for folder in folders:
        for expect_valid, kind in ((True, "valid"), (False, "invalid")):
            for ex in sorted((root / folder / "examples" / kind).glob("*.json")):
                label = f"{folder}/{kind}/{ex.name}"
                key = (folder, ex.name.split(".")[0] + ".schema.json")
                if key not in schemas:
                    print(f"FAIL {label}: no schema {key[1]}")
                    failures += 1
                    continue
                validator = Draft202012Validator(
                    schemas[key],
                    registry=registry,
                    format_checker=Draft202012Validator.FORMAT_CHECKER,
                )
                errors = list(validator.iter_errors(json.loads(ex.read_text(encoding="utf-8"))))
                if expect_valid and errors:
                    print(f"FAIL {label}: {errors[0].message}")
                    failures += 1
                elif not expect_valid and not errors:
                    print(f"FAIL {label}: unexpectedly passed")
                    failures += 1
                else:
                    why = "" if expect_valid else f"  ({errors[0].message[:70]})"
                    print(f"ok   {label}{why}")

    from openapi_spec_validator import validate
    from openapi_spec_validator.readers import read_from_filename

    spec, base_uri = read_from_filename(str(root / "http" / "openapi.yaml"))
    validate(spec, base_uri=base_uri)
    print("openapi ok")

    print("ALL OK" if failures == 0 else f"{failures} FAILURE(S)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(pathlib.Path(sys.argv[1])))
