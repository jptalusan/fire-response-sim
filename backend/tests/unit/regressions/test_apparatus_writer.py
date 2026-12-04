"""Regression: create_stations_csv_from_payload writer behavior.

Pins:
  - Suppression_Chief / EMS_Chief counts land in the correct columns.
  - The 'Engine' -> 'Engine_ID' payload rename still works.
An apparatus type with no simulator column (e.g. the legacy bare 'Chief')
raises; test_boundaries.py covers that.
"""

from __future__ import annotations

import csv

import pytest

from engine.simulation import create_stations_csv_from_payload

from tests.real_data import REAL_DATA_DIR, requires_real_data

REAL_STATIONS_CSV = REAL_DATA_DIR / "stations_with_apparatus.csv"
pytestmark = requires_real_data

PAYLOAD = [
    {
        "id": "0", "name": "Station A", "lat": 36.1, "lon": -86.1,
        "apparatus": [
            {"type": "Suppression_Chief", "count": 2},
            {"type": "EMS_Chief", "count": 1},
        ],
    },
    {
        "id": "1", "name": "Station B", "lat": 36.2, "lon": -86.2,
        "apparatus": [
            {"type": "Engine", "count": 1},
            {"type": "Medic", "count": 1},
        ],
    },
]


@pytest.fixture
def written_rows(tmp_path):
    out_path = tmp_path / "user_stations.csv"
    create_stations_csv_from_payload(PAYLOAD, out_path)
    with open(out_path, newline="") as f:
        return list(csv.reader(f))


def test_header_matches_real_stations_csv_header_exactly(written_rows):
    header = ",".join(written_rows[0])
    real_header = REAL_STATIONS_CSV.read_text().splitlines()[0]
    assert header == real_header


def test_chief_counts_written_to_correct_columns(written_rows):
    header = written_rows[0]
    row0 = dict(zip(header, written_rows[1]))
    assert row0["Suppression_Chief"] == "2"
    assert row0["EMS_Chief"] == "1"


def test_engine_payload_type_renamed_to_engine_id_column(written_rows):
    header = written_rows[0]
    assert "Engine" not in header  # renamed away entirely, only Engine_ID exists
    row1 = dict(zip(header, written_rows[2]))
    assert row1["Engine_ID"] == "1"
    assert row1["Medic"] == "1"

