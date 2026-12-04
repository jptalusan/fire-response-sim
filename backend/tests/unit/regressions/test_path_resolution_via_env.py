"""Regression: paths and OSRM settings come only from the environment.

core.config used to derive BASE_DIR / DATA_DIR / LOGS_DIR from __file__'s parent
chain (wrong once installed into site-packages) and to fall back to localhost
for an unresolvable OSRM_HOST. Every one of these is now required: a missing
variable stops start-up with "<NAME> is not set". engine.incidents_variants'
BUNDLE_DIR must still follow DATA_DIR.
"""

from __future__ import annotations

import importlib

import pytest

import core.config as config

REQUIRED = ("DATA_DIR", "LOGS_DIR", "STORAGE_ROOT", "SIMULATOR_BINARY", "DATABASE_URL", "OSRM_HOST", "OSRM_PORT")


@pytest.fixture(autouse=True)
def _restore_config_state(monkeypatch):
    """Each test reloads core.config with a changed environment. Put the
    environment back first, then reload both modules from it."""
    yield
    monkeypatch.undo()
    importlib.reload(config)
    import engine.incidents_variants as variants
    importlib.reload(variants)


@pytest.mark.parametrize("name", REQUIRED)
def test_missing_required_variable_names_it(monkeypatch, name):
    monkeypatch.delenv(name)
    with pytest.raises(RuntimeError, match=f"^{name} is not set$"):
        importlib.reload(config)


@pytest.mark.parametrize("name", REQUIRED)
def test_blank_required_variable_counts_as_missing(monkeypatch, name):
    monkeypatch.setenv(name, "   ")
    with pytest.raises(RuntimeError, match=f"^{name} is not set$"):
        importlib.reload(config)


def test_incidents_variants_bundle_dir_follows_data_dir_env(monkeypatch, tmp_path):
    fake_data_dir = tmp_path / "custom_data"
    monkeypatch.setenv("DATA_DIR", str(fake_data_dir))
    monkeypatch.delenv("GROWTH_V1_DATA_DIR", raising=False)
    importlib.reload(config)

    import engine.incidents_variants as variants
    importlib.reload(variants)

    assert variants.BUNDLE_DIR == fake_data_dir / "models" / "growth_poisson_v1", (
        "engine.incidents_variants.BUNDLE_DIR did not follow the DATA_DIR env override -- "
        "it must resolve via core.config.DATA_DIR, not its own __file__.parents walk-up."
    )
