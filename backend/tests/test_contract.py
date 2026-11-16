import json
import pathlib

import jsonschema

ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


def _check(schema_name: str, example_name: str) -> None:
    schema = json.loads((ROOT / schema_name).read_text())
    example = json.loads((ROOT / example_name).read_text())
    jsonschema.validate(example, schema)


def test_state_example_matches_schema():
    _check("panel-state.v1.schema.json", "panel-state.v1.example.json")


def test_mac_example_matches_schema():
    _check("panel-mac.v1.schema.json", "panel-mac.v1.example.json")
