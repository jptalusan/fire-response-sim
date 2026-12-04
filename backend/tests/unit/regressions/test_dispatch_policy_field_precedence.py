"""Regression: only the top-level `dispatch_policy` picks the dispatch policy.
`models.dispatch` was a dead field; the strict payload schema now rejects it,
so it can neither take precedence nor act as a silent fallback.

We patch asyncio.create_subprocess_exec (no real C++ simulator) and inspect
the --DISPATCH_POLICY argv entry.
"""

from __future__ import annotations

import logging
from pathlib import Path

import pytest
from pydantic import ValidationError

from backend.schemas.sim import SimConfig

from .conftest import arg_value, run_simulation_with_dirs, sim_config

# `captured_subprocess_call` fixture comes from tests/unit/regressions/conftest.py


async def test_top_level_dispatch_policy_nearest_maps_to_nearest(
    tmp_path: Path, captured_subprocess_call
):
    await run_simulation_with_dirs(tmp_path, sim_config(dispatch_policy="nearest"))
    assert arg_value(captured_subprocess_call["argv"], "--DISPATCH_POLICY") == "NEAREST"


async def test_top_level_dispatch_policy_firebeats_maps_to_firebeats(
    tmp_path: Path, captured_subprocess_call
):
    await run_simulation_with_dirs(tmp_path, sim_config(dispatch_policy="firebeats"))
    assert arg_value(captured_subprocess_call["argv"], "--DISPATCH_POLICY") == "FIREBEATS"


async def test_missing_dispatch_policy_runs_firebeats_with_one_warning(
    tmp_path: Path, captured_subprocess_call, caplog
):
    """The earlier backend ran FIREBEATS when dispatch_policy was missing; so does this."""
    with caplog.at_level(logging.WARNING, logger="engine.simulation"):
        await run_simulation_with_dirs(tmp_path, sim_config())
    assert arg_value(captured_subprocess_call["argv"], "--DISPATCH_POLICY") == "FIREBEATS"
    warnings = [r.getMessage() for r in caplog.records if "dispatch_policy is empty" in r.getMessage()]
    assert warnings == ["simulation: dispatch_policy is empty; defaulting to FIREBEATS"]


def test_models_dispatch_field_is_rejected():
    """The payload is strict: `models.dispatch` is an unknown field and fails
    validation instead of being silently ignored."""
    with pytest.raises(ValidationError, match="dispatch"):
        SimConfig.model_validate(sim_config(models={
            "incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based",
            "dispatch": "nearest",
        }))
