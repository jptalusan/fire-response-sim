"""Regression: the end date of a range is inclusive.

The historical filter compared datetime <= end at midnight and the synthetic
generators stopped at the end date's midnight, so the last day was dropped.
CACHE_VERSION is bumped so files cached under the old rule are not served.
"""

from __future__ import annotations

from datetime import date

import pandas as pd

import engine.simulation as simulation
from engine.incidents import predict_incidents_with_types_and_coordinates
from engine.incidents_variants import predict_incidents
from tests.real_data import requires_growth_bundle, requires_real_data

SOURCE = (
    "incident_id,lat,lon,incident_type,incident_level,datetime,category\n"
    "1,36.1,-86.7,Building fire,High,2024-06-01 23:59:00,Nine\n"
    "2,36.1,-86.7,Building fire,High,2024-06-02 00:00:00,Nine\n"
)
DAY = date(2024, 6, 1)


def _historical(data_dir) -> pd.DataFrame:
    return pd.read_csv(simulation.get_or_create_historical_incidents(DAY, DAY, "fire", data_dir))


def test_one_day_historical_range_includes_23_59(tmp_path):
    (tmp_path / "incidents_export_apparatus_fire.csv").write_text(SOURCE)
    assert _historical(tmp_path)["incident_id"].tolist() == [1]


def test_old_version_cache_file_is_ignored(monkeypatch, tmp_path):
    (tmp_path / "incidents_export_apparatus_fire.csv").write_text(SOURCE)
    monkeypatch.setattr(simulation, "CACHE_VERSION", 1)
    stale = simulation.get_or_create_historical_incidents(DAY, DAY, "fire", tmp_path)
    with open(stale, "w") as f:
        f.write(SOURCE.splitlines()[0] + "\n")
    monkeypatch.undo()
    assert _historical(tmp_path)["incident_id"].tolist() == [1]


@requires_growth_bundle
def test_one_day_growth_v1_range_covers_the_whole_day():
    df = predict_incidents(str(DAY), str(DAY), seed=1, incident_type="ems_fire")
    times = pd.to_datetime(df["datetime"])
    assert (times.dt.date == DAY).all()
    assert times.max() >= pd.Timestamp("2024-06-01 23:00")


@requires_real_data
def test_one_day_legacy_range_is_not_empty():
    df = predict_incidents_with_types_and_coordinates(str(DAY), str(DAY), incident_type="fire")
    assert len(df) > 0
    assert (pd.to_datetime(df["datetime"]).dt.date == DAY).all()
