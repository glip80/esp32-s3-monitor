import json
import pathlib

import jsonschema
import pytest
from pydantic import ValidationError

from app.models import DevicesSection, MacDocument, StateDocument

ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


def _load(name: str) -> dict:
    return json.loads((ROOT / name).read_text())


def _check(schema_name: str, example_name: str) -> None:
    jsonschema.validate(_load(example_name), _load(schema_name))


def test_state_example_matches_schema():
    _check("panel-state.v1.schema.json", "panel-state.v1.example.json")


def test_mac_example_matches_schema():
    _check("panel-mac.v1.schema.json", "panel-mac.v1.example.json")


def test_examples_parse_into_the_models():
    StateDocument.model_validate(_load("panel-state.v1.example.json"))
    MacDocument.model_validate(_load("panel-mac.v1.example.json"))


def test_every_section_schema_requires_rev():
    state = _load("panel-state.v1.schema.json")
    for section in ("weather", "devices", "cameras"):
        definition = state["$defs"][section]
        assert "rev" in definition["required"], section
        assert definition["properties"]["rev"]["minimum"] == 0, section

    mac = _load("panel-mac.v1.schema.json")["$defs"]["mac"]
    assert "rev" in mac["required"]
    assert mac["properties"]["rev"]["minimum"] == 0


def test_negative_section_rev_is_rejected():
    with pytest.raises(ValidationError):
        DevicesSection(total=0, active_total=0, items=[], rev=-1)
