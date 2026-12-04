"""Location of the real data bundle for tests that read production files.

Set FIRE_TEST_DATA_DIR to the data folder; it defaults to the repo's data/.
Tests that need it are skipped when it is absent.
"""

import os
import json
from pathlib import Path

import pytest

REAL_DATA_DIR = Path(
    os.environ.get("FIRE_TEST_DATA_DIR", Path(__file__).resolve().parents[2] / "data")
)

requires_real_data = pytest.mark.skipif(
    not (REAL_DATA_DIR / "stations_with_apparatus.csv").is_file(),
    reason=f"FIRE_TEST_DATA_DIR not available ({REAL_DATA_DIR})",
)

GROWTH_BUNDLE_DIR = REAL_DATA_DIR / "models" / "growth_poisson_v1"

requires_growth_bundle = pytest.mark.skipif(
    not (GROWTH_BUNDLE_DIR / "growth_poisson_v1.pkl").is_file(),
    reason=f"growth_poisson_v1 bundle not available ({GROWTH_BUNDLE_DIR})",
)


PLAN_HEADER = "Enum,Category,Description," + ",".join(
    ("Engine_ID", "Truck", "Rescue", "Hazard", "Squad", "FAST", "Medic",
     "Brush", "Boat", "UTV", "REACH", "Suppression_Chief", "EMS_Chief")
)
STATIONS_HEADER = "StationID,Stations,lat,lon,Address," + PLAN_HEADER.split(",", 3)[3]


def make_stub_data_dir(root: Path, station_ids=("0", "1", "2")) -> Path:
    """A data folder with every always-required file present (mostly empty),
    a ResponsePlan.csv with the apparatus header and a roster with the given ids."""
    from core.inputs import ALWAYS_REQUIRED

    for name in ALWAYS_REQUIRED:
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    (root / "ResponsePlan.csv").write_text(PLAN_HEADER + "\n")
    (root / "bounds.geojson").write_text(json.dumps({"type": "FeatureCollection", "features": [{
        "type": "Feature", "properties": {},
        "geometry": {"type": "Polygon", "coordinates": [[[-87.1, 35.9], [-86.4, 35.9], [-86.4, 36.5], [-87.1, 36.5], [-87.1, 35.9]]]},
    }]}))
    rows = [f"{sid},Station {sid},36.1,-86.7,Addr {sid},1,,,,,,1,,,,,," for sid in station_ids]
    (root / "stations_with_apparatus.csv").write_text("\n".join([STATIONS_HEADER, *rows]) + "\n")
    return root


def make_stub_simulator(folder: Path, body: str = "exit 0") -> Path:
    """An executable shell script standing in for the C++ simulator."""
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / "fire_simulator"
    path.write_text(f"#!/bin/sh\n{body}\n")
    path.chmod(0o755)
    return path
