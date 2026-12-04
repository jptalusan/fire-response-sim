"""Regression: synthetic incidents depend only on the seed.

Incident coordinates, categories, types, levels and the legacy model's
inter-arrival times were drawn from the global np.random, so the same seed
gave different synthetic incidents. Each draw now uses the seeded rng.
CACHE_VERSION is bumped so files cached under the old rule are not served.
"""

from __future__ import annotations

import geopandas as gpd
import numpy as np
from shapely.geometry import box

import engine.simulation as simulation
from backend.schemas.sim import SimConfig
from engine.incidents import (
    generate_random_coordinates_in_cell,
    predict_incidents_with_types_and_coordinates,
    random_incident_selector,
)
from tests.payloads import sim_config
from tests.real_data import requires_growth_bundle, requires_real_data

PROBS = {0: {"categories": {"A": 0.5, "B": 0.5},
             "incident_types": {"A": {"a1": 0.5, "a2": 0.5}, "B": {"b1": 0.5, "b2": 0.5}}}}
GRID = gpd.GeoDataFrame({"cell_id": [1], "geometry": [box(-86.8, 36.1, -86.7, 36.2)]})


def _draws(seed: int, global_seed: int) -> list:
    np.random.seed(global_seed)
    rng = np.random.default_rng(seed)
    return [(random_incident_selector(0, PROBS, rng), generate_random_coordinates_in_cell(1, GRID, rng))
            for _ in range(20)]


def test_helpers_draw_from_the_given_rng():
    assert _draws(seed=3, global_seed=1) == _draws(seed=3, global_seed=2)


@requires_growth_bundle
def test_same_seed_gives_identical_growth_v1_csv(tmp_path):
    config = SimConfig.model_validate(sim_config(
        models={"incident": "synthetic_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
        date_range={"start_date": "2024-06-01", "end_date": "2024-06-02"},
        seed=7,
    ))
    texts = []
    for global_seed in (1, 2):
        np.random.seed(global_seed)
        texts.append(open(simulation._create_synthetic_incidents(config, tmp_path / str(global_seed))).read())
    assert texts[0] == texts[1]


@requires_real_data
def test_same_seed_gives_identical_legacy_incidents():
    frames = []
    for global_seed in (1, 2):
        np.random.seed(global_seed)
        frames.append(predict_incidents_with_types_and_coordinates("2024-06-01", "2024-06-01", "fire", seed=7))
    assert len(frames[0]) > 0
    assert frames[0].equals(frames[1])
