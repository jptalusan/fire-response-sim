"""The configs the UI sends (captured by frontend/scripts/capture_payloads.ts)
pass the strict backend schema. Regenerate the fixtures with
`npx tsx frontend/scripts/capture_payloads.ts` after changing toSimIntent."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

import core.config as config
from backend.schemas.sim import SimConfig, parse_payload
from core.inputs import firebeats_roster_error
from tests.real_data import make_stub_data_dir

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"


def _fixture(name: str) -> dict:
    return json.loads((FIXTURES / f"frontend_payload_{name}.json").read_text())


@pytest.mark.parametrize("name", ["default", "custom", "optimized"])
def test_frontend_payload_parses(name):
    parsed = parse_payload("run-simulation", _fixture(name))
    assert isinstance(parsed, SimConfig)


def test_frontend_comparison_payload_parses():
    parse_payload("run-comparison", {"baseline": _fixture("default"), "newConfig": _fixture("custom")})


def test_firebeats_default_fixture_matches_stub_roster(monkeypatch, tmp_path):
    monkeypatch.setattr(config, "DATA_DIR", make_stub_data_dir(tmp_path))
    parsed = parse_payload("run-simulation", _fixture("default"))
    assert parsed.dispatch_policy == "firebeats"
    assert firebeats_roster_error(parsed) is None
