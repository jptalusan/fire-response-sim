"""Regression: the first responder per incident is one whole
station_report row, not a mix of columns from several rows.

groupby('IncidentID').first() took the first non-null value per column, so a
NaN in the fastest unit's row was filled from a slower unit's row. Incidents
dispatched but missing from incident_report.csv (still in progress when the
run ended) are counted and reported as unmatched_incidents.
"""

from __future__ import annotations

import asyncio
import logging
from pathlib import Path

import pytest

import engine.simulation as simulation
from backend.schemas.sim import SimConfig
from engine.results import calculate_average_response_times_by_incident_type, summarize_station_report_as_json
from .conftest import HISTORICAL_FIRE_CSV, make_fake_process, sim_config

STATION_HEADER = "IncidentID,Time,TravelTimeToIncident,StationID,Type,IncidentLat,IncidentLon\n"

# Incident 0: S1 arrives first but its row has no location; S2 arrives later.
# Incident 1: dispatched but absent from incident_report (still in progress).
STATION_ROWS = (
    "0,2024-06-01 10:00:00,100,S1,Engine,,\n"
    "0,2024-06-01 10:00:00,200,S2,Engine,36.2,-86.2\n"
    "1,2024-06-01 11:00:00,150,S2,Engine,36.3,-86.3\n"
)
INCIDENT_REPORT = (
    "IncidentIndex,IncidentID,Responded,Resolved\n"
    "0,1,2024-06-01 10:00:00,2024-06-01 11:00:00\n"
)


def _reports(tmp_path: Path, incident_report: str = INCIDENT_REPORT) -> tuple[str, str]:
    station = tmp_path / "station_report.csv"
    station.write_text(STATION_HEADER + STATION_ROWS)
    report = tmp_path / "incident_report.csv"
    report.write_text(incident_report)
    return str(station), str(report)


def test_first_responder_row_is_not_mixed(tmp_path):
    station, report = _reports(tmp_path)
    summary = summarize_station_report_as_json(station, report)[0]
    s1 = next(entry["S1"] for entry in summary if "S1" in entry)
    assert s1["travel_times"] == [100]
    assert s1["incident_locations"] == [(None, None)]


def test_duplicate_incident_report_index_names_the_file(tmp_path):
    station, report = _reports(tmp_path, INCIDENT_REPORT + "0,1,2024-06-01 10:00:00,2024-06-01 11:00:00\n")
    with pytest.raises(ValueError, match="incident_report.csv"):
        summarize_station_report_as_json(station, report)


def test_by_type_counts_unmatched_and_dedupes_incident_data(tmp_path, caplog):
    station, report = _reports(tmp_path)
    incidents = tmp_path / "incidents.csv"
    incidents.write_text(HISTORICAL_FIRE_CSV + HISTORICAL_FIRE_CSV.splitlines()[1] + "\n")
    with caplog.at_level(logging.WARNING, logger="engine.results"):
        summary, unmatched = calculate_average_response_times_by_incident_type(station, report, str(incidents))
    assert summary == [{"Building fire": {"average_travel_time": 100.0, "travel_time_p90": 100.0, "incident_count": 1}}]
    assert unmatched == 1
    assert "1 duplicate incident_id row" in caplog.text
    assert "1 incident(s) in" in caplog.text and "have no row in" in caplog.text


def test_run_result_reports_unmatched_incidents(monkeypatch, tmp_path):
    data_dir, logs_dir = tmp_path / "data", tmp_path / "logs"
    data_dir.mkdir()
    logs_dir.mkdir()
    (data_dir / "incidents_export_apparatus_fire.csv").write_text(HISTORICAL_FIRE_CSV)

    async def fake_simulator(*args, **kwargs):
        _reports(Path(kwargs["cwd"]))
        return make_fake_process(returncode=0)

    monkeypatch.setattr(simulation.asyncio, "create_subprocess_exec", fake_simulator)
    result = asyncio.run(simulation.run_simulation_internal(
        SimConfig.model_validate(sim_config()), data_dir, logs_dir, tmp_path))
    assert result["status"] == "success", result
    assert result["unmatched_incidents"] == 1
