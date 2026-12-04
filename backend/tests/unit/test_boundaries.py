"""Every boundary check added in Phase B fails loudly with its message.

One test (or one parametrized case) per check: config parsing, the payload
schema, the submit route, start-up, the worker, the engine and the routes.
"""

from __future__ import annotations

import asyncio
import logging
import os
import socket
import subprocess
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path

import pandas as pd
import pytest
from fastapi.testclient import TestClient
from jose import jwt
from pydantic import ValidationError
from sqlalchemy import text
from sqlalchemy.exc import OperationalError

import core.config as config
import engine.simulation as simulation
from backend.config import load_settings
from backend.schemas.auth import RegisterRequest
from backend.schemas.incidents import DateRangeStartEnd
from backend.schemas.sim import JobSubmitRequest, SimConfig
from backend.services import auth as auth_svc
from backend.services import simulator as sim_mod
from core.inputs import APPARATUS_COLUMNS, startup_missing
from core.logging_setup import LOG_FORMAT, setup_logging
from db import crud
from db.models import Job
from db.session import engine
from engine.results import summarize_station_report_as_json
from worker import processor
from tests.payloads import comparison, sim_config
from tests.real_data import make_stub_data_dir, make_stub_simulator


# ConfigError is read from the module at call time (or caught as its base,
# RuntimeError): test_path_resolution_via_env
# reloads core.config, which replaces the class.


@pytest.fixture
def stub_data(monkeypatch, tmp_path) -> Path:
    """DATA_DIR pointed at a stub tree (roster ids 0..2, every always-required file)."""
    data_dir = make_stub_data_dir(tmp_path / "data")
    monkeypatch.setattr(config, "DATA_DIR", data_dir)
    return data_dir


# ---------- core.config helpers ----------

@pytest.mark.parametrize(
    "call, env, message",
    [
        (lambda: config._require("X_VAR"), "", "X_VAR is not set"),
        (lambda: config._require_int("X_VAR", 1, 10), "11", r"X_VAR must be an integer in \[1, 10\], got '11'"),
        (lambda: config._require_int("X_VAR", 1, 10), "abc", r"X_VAR must be an integer in \[1, 10\], got 'abc'"),
        (lambda: config._int("X_VAR", 5, 1, 10), "0", r"X_VAR must be an integer in \[1, 10\], got '0'"),
        (lambda: config._choice("X_VAR", ("a", "b"), "a"), "c", r"X_VAR must be one of \['a', 'b'\], got 'c'"),
        (lambda: config._bool("X_VAR", False), "maybe", "X_VAR must be one of .*got 'maybe'"),
        (lambda: config.positive_float("X_VAR", 1.0), "abc", "X_VAR must be a number > 0, got 'abc'"),
        (lambda: config.positive_float("X_VAR", 1.0), "0", "X_VAR must be a number > 0, got '0'"),
        (lambda: config.positive_float("X_VAR", 1.0), "-2", "X_VAR must be a number > 0, got '-2'"),
        (lambda: config.positive_float("X_VAR", 1.0), "nan", "X_VAR must be a number > 0, got 'nan'"),
    ],
)
def test_config_helpers_name_the_variable(monkeypatch, call, env, message):
    monkeypatch.setenv("X_VAR", env)
    with pytest.raises(config.ConfigError, match=message):
        call()


def test_config_defaults_apply_when_unset(monkeypatch):
    monkeypatch.delenv("X_VAR", raising=False)
    assert config._int("X_VAR", 5, 1, 10) == 5
    assert config._choice("X_VAR", ("a", "b"), "b") == "b"
    assert config._bool("X_VAR", True) is True
    assert config.positive_float("X_VAR", 2.5) == 2.5


@pytest.mark.parametrize("name", ["JOB_TIMEOUT_SEC", "CANCEL_POLL_SEC", "WORKER_POLL_INTERVAL"])
def test_worker_refuses_to_start_with_a_bad_interval(name):
    src = Path(__file__).resolve().parents[2] / "src"
    r = subprocess.run([sys.executable, "-c", "import worker.main"], cwd=src, env={**os.environ, name: "0"},
                       capture_output=True, text=True)
    assert r.returncode != 0
    assert f"ConfigError: {name} must be a number > 0, got '0'" in r.stderr


def test_samesite_none_requires_secure(monkeypatch):
    monkeypatch.setenv("COOKIE_SAMESITE", "none")
    monkeypatch.setenv("COOKIE_SECURE", "false")
    with pytest.raises(RuntimeError, match="COOKIE_SAMESITE=none requires COOKIE_SECURE=true"):
        load_settings()


# ---------- payload schema ----------

def _stations(*specs):
    return [
        {"id": sid, "name": f"S{sid}", "lat": lat, "lon": -86.7, "apparatus": apparatus}
        for sid, lat, apparatus in specs
    ]


ENGINE = [{"type": "Engine", "count": 1}]


@pytest.mark.parametrize(
    "overrides, message",
    [
        ({"bogus": 1}, "Extra inputs are not permitted"),
        ({"models": {"incident": "historical_incidents", "serviceTime": "constant"}},
         "serviceTime 'constant' is not supported by the simulator"),
        ({"date_range": {"start_date": "2024-06-03", "end_date": "2024-06-01"}},
         "start_date 2024-06-03 is after end_date 2024-06-01"),
        ({"date_range": {"start_date": "2024-01-01", "end_date": "2025-01-02"}},
         "date range spans 367 days; the limit is 366"),
        ({"date_range": {"start_date": "2024-13-01", "end_date": "2024-12-31"}}, "start_date"),
        ({"date_range": {"start_date": "2024-06-01Tnoon", "end_date": "2024-06-03"}}, "start_date"),
        ({"station_data": "custom_stations",
          "stations": _stations(("1", 36.1, ENGINE), ("1", 36.2, ENGINE))}, "duplicate station id '1'"),
        ({"station_data": "custom_stations",
          "stations": _stations(("1", 36.1, [{"type": "Medic", "count": 1}]))}, "stations need at least one Engine"),
        ({"station_data": "custom_stations", "disable_ems": False, "stations": _stations(("1", 36.1, ENGINE))},
         "stations need at least one Medic when disable_ems is false"),
        ({"station_data": "custom_stations", "stations": []},
         "stations must not be empty; omit it to use the default roster"),
        ({"station_data": "custom_stations", "stations": _stations((" ", 36.1, ENGINE))},
         "station id must not be blank"),
        ({"station_data": "custom_stations"}, "station_data 'custom_stations' requires stations"),
        ({"station_data": "custom_stations", "stations": _stations(("1", 91, ENGINE))}, "less than or equal to 90"),
        ({"station_data": "custom_stations", "stations": _stations(("0", 36.1, ENGINE), ("2", 36.2, ENGINE))},
         "station ids must be '0' to '1' in order, because the simulator indexes stations by position; "
         "position 1 has '2'"),
    ],
)
def test_schema_rejects(overrides, message):
    with pytest.raises(ValidationError, match=message):
        SimConfig.model_validate(sim_config(**overrides))


def test_schema_accepts_midnight_datetime():
    parsed = SimConfig.model_validate(sim_config(date_range={"start_date": "2024-06-01T00:00:00",
                                                             "end_date": "2024-06-03"}))
    assert str(parsed.date_range.start_date) == "2024-06-01"


def test_schema_uses_the_date_part_of_a_datetime_with_a_time():
    parsed = SimConfig.model_validate(sim_config(date_range={"start_date": "2024-06-01T05:00:00.000Z",
                                                             "end_date": "2024-06-03T23:30:00"}))
    assert (str(parsed.date_range.start_date), str(parsed.date_range.end_date)) == ("2024-06-01", "2024-06-03")


def test_schema_rejects_a_malformed_datetime():
    with pytest.raises(ValidationError, match="start_date"):
        SimConfig.model_validate(sim_config(date_range={"start_date": "2024-13-45T00:00:00",
                                                        "end_date": "2024-06-03"}))


def test_incidents_date_range_uses_the_date_part_of_a_datetime_with_a_time():
    parsed = DateRangeStartEnd.model_validate({"start": "2024-06-01T05:00:00.000Z", "end": "2024-06-03T05:00:00.000Z"})
    assert (str(parsed.start), str(parsed.end)) == ("2024-06-01", "2024-06-03")


def test_incidents_date_range_rejects_start_after_end():
    with pytest.raises(ValidationError, match="start 2024-06-03 is after end 2024-06-01"):
        DateRangeStartEnd.model_validate({"start": "2024-06-03", "end": "2024-06-01"})


def test_priority_above_ten_rejected():
    with pytest.raises(ValidationError, match="less than or equal to 10"):
        JobSubmitRequest.model_validate({"kind": "run-simulation", "payload": sim_config(), "priority": 11})


# ---------- POST /api/jobs ----------

def test_submit_unknown_field_returns_422_with_field_detail(client, auth_headers):
    r = client.post("/api/jobs", headers=auth_headers, json={"payload": sim_config(bogus=1)})
    assert r.status_code == 422
    assert r.json()["detail"][0]["loc"] == ["bogus"]


def test_submit_bare_chief_returns_422_naming_allowed_types(client, auth_headers):
    stations = _stations(("0", 36.1, ENGINE + [{"type": "Chief", "count": 1}]))
    r = client.post("/api/jobs", headers=auth_headers,
                    json={"payload": sim_config(station_data="custom_stations", stations=stations)})
    assert r.status_code == 422
    detail = r.json()["detail"][0]
    assert detail["loc"] == ["stations", 0, "apparatus", 1, "type"]
    assert "'Suppression_Chief' or 'EMS_Chief'" in detail["msg"]


def test_submit_firebeats_with_non_default_roster_returns_422(client, auth_headers, stub_data):
    stations = _stations(("0", 36.1, ENGINE), ("1", 36.2, ENGINE))
    payload = sim_config(dispatch_policy="firebeats", station_data="custom_stations", stations=stations)
    (stub_data / "beats.bin").touch()
    r = client.post("/api/jobs", headers=auth_headers, json={"payload": payload})
    assert r.status_code == 422
    assert r.json()["detail"] == "dispatch_policy 'firebeats' needs the default station roster: ids differ at position 2"


def test_submit_custom_roster_without_dispatch_policy_returns_422(client, auth_headers, stub_data):
    payload = sim_config(station_data="custom_stations", stations=_stations(("0", 36.1, ENGINE), ("1", 36.2, ENGINE)))
    del payload["dispatch_policy"]
    (stub_data / "beats.bin").touch()
    r = client.post("/api/jobs", headers=auth_headers, json={"payload": payload})
    assert r.status_code == 422
    assert r.json()["detail"] == (
        "an empty dispatch_policy (defaults to 'firebeats') needs the default station roster: ids differ at position 2"
    )


def test_schema_accepts_the_roster_address_field():
    stations = _stations(("0", 36.1, ENGINE))
    stations[0]["address"] = "100 Main St"
    SimConfig.model_validate(sim_config(station_data="custom_stations", stations=stations))


def test_submit_station_outside_bounds_returns_422(client, auth_headers, stub_data):
    stations = _stations(("0", 36.1, ENGINE), ("1", 40.0, ENGINE))
    payload = sim_config(station_data="custom_stations", stations=stations)
    r = client.post("/api/jobs", headers=auth_headers, json={"payload": payload})
    assert r.status_code == 422
    assert r.json()["detail"] == f"stations outside {stub_data / 'bounds.geojson'}: '1' at (40.0, -86.7)"


def test_submit_firebeats_checks_both_comparison_legs(client, auth_headers, stub_data):
    (stub_data / "beats.bin").touch()
    new = {"dispatch_policy": "firebeats", "station_data": "custom_stations",
           "stations": _stations(("0", 36.1, ENGINE))}
    r = client.post("/api/jobs", headers=auth_headers,
                    json={"kind": "run-comparison", "payload": comparison(**new)})
    assert r.status_code == 422
    assert "ids differ at position 1" in r.json()["detail"]


def test_submit_missing_inputs_returns_422_listing_paths(client, auth_headers, stub_data):
    r = client.post("/api/jobs", headers=auth_headers, json={"payload": sim_config(disable_ems=False)})
    assert r.status_code == 422
    detail = r.json()["detail"]
    assert detail.startswith("missing data files: ")
    assert str(stub_data / "ems_stats" / "hospital_locations.csv") in detail


# ---------- start-up ----------

def test_startup_missing_lists_files_and_app_refuses_to_start(monkeypatch, tmp_path):
    from backend.main import app

    monkeypatch.setattr(config, "DATA_DIR", tmp_path)
    problems = startup_missing()
    assert f"missing data file {tmp_path / 'ResponsePlan.csv'}" in problems
    with pytest.raises(RuntimeError, match="startup check failed: missing data file"):
        with TestClient(app):
            pass


def test_startup_missing_flags_a_non_executable_binary(monkeypatch, tmp_path, stub_data):
    binary = tmp_path / "sim"
    binary.write_text("")
    monkeypatch.setattr(config, "SIMULATOR_BINARY", binary)
    assert f"SIMULATOR_BINARY {binary} is not an executable file" in startup_missing()


def test_startup_missing_flags_plan_header_without_apparatus_columns(stub_data):
    plan = stub_data / "ResponsePlan.csv"
    plan.write_text("StationID,Engine_ID\n")
    assert f"{plan} header is missing apparatus columns {list(APPARATUS_COLUMNS[1:])}" in startup_missing()


def test_startup_missing_flags_unwritable_directories(monkeypatch, tmp_path, stub_data):
    absent, a_file = tmp_path / "absent", tmp_path / "a_file"
    a_file.write_text("")
    monkeypatch.setattr(config, "LOGS_DIR", absent)
    monkeypatch.setattr(config, "STORAGE_ROOT", a_file)
    problems = startup_missing()
    assert f"LOGS_DIR {absent} is not a writable directory" in problems
    assert f"STORAGE_ROOT {a_file} is not a writable directory" in problems


# ---------- worker ----------

HISTORICAL_FIRE_CSV = (
    "incident_id,lat,lon,incident_type,incident_level,datetime,category\n"
    "1,36.1,-86.7,Building fire,High,2024-06-01 10:00:00,Nine\n"
)

FAILING_SIMULATOR = """
for arg in "$@"; do
  case "$arg" in --LOGS_PATH=*) echo "sim log last line" > "${arg#--LOGS_PATH=}";; esac
done
echo "FATAL: bad option --BOGUS" >&2
exit 2
"""


def _job(db, payload, kind="run-simulation"):
    user = crud.get_user(db, "boundary") or crud.create_user(db, "boundary", "h")
    return crud.create_job(db, user_id=user.id, kind=kind, payload=payload)


def test_simulator_exit_2_stores_code_and_both_tails(db_session, monkeypatch, tmp_path, stub_data):
    (stub_data / "incidents_export_apparatus_fire.csv").write_text(HISTORICAL_FIRE_CSV)
    monkeypatch.setattr(config, "SIMULATOR_BINARY", make_stub_simulator(tmp_path / "bin", FAILING_SIMULATOR))
    job = _job(db_session, sim_config())
    processor.process_job(db_session, job, logs_root=tmp_path / "logs", preflight=lambda c: None)

    db_session.expire_all()
    error = crud.get_job(db_session, job.id).error
    sim_log = tmp_path / "logs" / f"job_{job.id}" / "sim.log"
    assert error.startswith(f"job_{job.id}: simulator exited with code 2; stderr tail: FATAL: bad option --BOGUS; ")
    assert f"sim.log tail ({sim_log}): sim log last line" in error


def test_comparison_failure_reports_both_legs():
    result = {"baseline": {"status": "error", "error": "A"}, "newConfig": {"status": "error", "error": "B"}}
    assert processor._extract_sim_error(result, "job_1") == "baseline: A; newConfig: B"


def _closed_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def test_preflight_fails_when_osrm_is_unreachable(monkeypatch, stub_data):
    port = _closed_port()
    monkeypatch.setattr(config, "OSRM_HOST", "127.0.0.1")
    monkeypatch.setattr(config, "OSRM_PORT", port)
    with pytest.raises(ConnectionError, match=f"OSRM unreachable at 127.0.0.1:{port}: "):
        processor.run_preflight(SimConfig.model_validate(sim_config()))


def test_preflight_fails_naming_missing_inputs(stub_data):
    with pytest.raises(FileNotFoundError, match="missing data files: .*beats.bin"):
        processor.run_preflight(SimConfig.model_validate(sim_config(dispatch_policy="firebeats")))


def _flaky_cancel_check(monkeypatch, errors: int):
    calls = {"n": 0}

    def check(db, job_id):
        calls["n"] += 1
        if calls["n"] <= errors:
            raise OperationalError("SELECT", {}, Exception("database is locked"))
        return True

    monkeypatch.setattr(crud, "is_cancel_requested", check)


def test_watchdog_tolerates_four_db_errors(monkeypatch):
    _flaky_cancel_check(monkeypatch, errors=4)
    with pytest.raises(processor._CancelledByUser):
        asyncio.run(processor._watch_cancel(1, 0))


def test_watchdog_fails_on_the_fifth_db_error(monkeypatch):
    _flaky_cancel_check(monkeypatch, errors=5)
    with pytest.raises(OperationalError):
        asyncio.run(processor._watch_cancel(1, 0))


class _HangingSim(sim_mod.Simulator):
    async def run(self, req):
        await asyncio.sleep(60)


def test_stop_event_fails_running_job_as_worker_stopped(db_session, tmp_path):
    job = _job(db_session, sim_config())
    processor.STOP_EVENT.set()
    try:
        processor.process_job(db_session, job, sim_factory=_HangingSim, timeout_sec=10, cancel_poll_sec=0.01,
                              logs_root=tmp_path, preflight=lambda c: None)
    finally:
        processor.STOP_EVENT.clear()
    db_session.expire_all()
    assert crud.get_job(db_session, job.id).error == "worker stopped (SIGTERM)"


def test_cancel_falls_through_when_worker_claimed_job_first(db_session):
    from db.session import SessionLocal

    job = _job(db_session, sim_config())
    assert job.status == "pending"  # db_session now holds the stale pending row
    other = SessionLocal()
    try:
        other.query(Job).filter(Job.id == job.id).update({"status": "running"})
        other.commit()
    finally:
        other.close()

    assert crud.request_cancel(db_session, job.id, job.user_id) == "cancel_requested"
    db_session.expire_all()
    row = crud.get_job(db_session, job.id)
    assert (row.status, row.cancel_requested) == ("running", True)


def test_fail_orphaned_running_jobs(db_session):
    running = _job(db_session, sim_config(seed=1))
    pending = _job(db_session, sim_config(seed=2))
    db_session.query(Job).filter(Job.id == running.id).update({"status": "running"})
    db_session.commit()

    assert crud.fail_orphaned_running_jobs(db_session, "worker restarted while job was running") == 1
    db_session.expire_all()
    assert crud.get_job(db_session, running.id).error == "worker restarted while job was running"
    assert crud.get_job(db_session, pending.id).status == "pending"


def test_sqlite_file_database_uses_wal_and_busy_timeout():
    assert ":memory:" not in str(engine.url)
    with engine.connect() as conn:
        assert conn.execute(text("PRAGMA journal_mode")).scalar() == "wal"
        assert conn.execute(text("PRAGMA busy_timeout")).scalar() == 30000


# ---------- routes ----------

def test_roster_missing_columns_returns_500(client, auth_headers, monkeypatch, tmp_path):
    from backend.routes import stations as stations_route

    (tmp_path / "stations_x.csv").write_text("StationID,Stations,lat,lon\n0,S,36.1,-86.7\n")
    monkeypatch.setattr(stations_route, "DATA_DIR", tmp_path)
    r = client.get("/api/stations/roster?file=stations_x.csv", headers=auth_headers)
    assert r.status_code == 500
    assert r.json()["detail"].startswith("roster stations_x.csv missing columns ['Address', 'Engine_ID'")


def test_get_stations_missing_data_dir_returns_500(client, auth_headers, monkeypatch, tmp_path):
    from backend.routes import stations as stations_route

    monkeypatch.setattr(stations_route, "DATA_DIR", tmp_path / "absent")
    r = client.get("/api/stations/get-stations", headers=auth_headers)
    assert r.status_code == 500
    assert r.json()["detail"] == f"data directory {tmp_path / 'absent'} does not exist"


def test_process_incidents_missing_column_returns_400(client, auth_headers):
    r = client.post("/api/incidents/process-incidents", headers={**auth_headers, "Content-Type": "text/csv"},
                    content=b"incident_type,when\nFire,2024-06-01\n")
    assert r.status_code == 400
    assert r.json()["detail"] == "CSV is missing required column 'datetime'"


@pytest.mark.parametrize(
    "body, detail",
    [
        (b"incident_type,datetime\nFire,2024-06-01\nFire,2024-06-02,extra\n",
         "CSV could not be parsed: Error tokenizing data. C error: Expected 2 fields in line 3, saw 3"),
        (b"incident_type,datetime\nFire,2024-06-01\nFire,notadate\n",
         "column 'datetime' has unparseable value 'notadate' in data row 2"),
        (b"incident_type,datetime\nFire,2024-06-01\nFire,\n",
         "column 'datetime' is blank in data row 2"),
        (b"incident_type,datetime\nFire,2024-06-01\n\n,2024-06-02\n",
         "column 'incident_type' is blank in data row 2"),
        (b"incident_type,datetime\nFire,2024-06-01,x\nFire,2024-06-02,y\n",
         "CSV rows have more fields than the header has columns"),
        (b"incident_type,datetime\nFire,2024-06-01\nFire,June\n",
         "column 'datetime' has unparseable value 'June' in data row 2"),
        (b"incident_type,datetime\nFire,2024-06-01\nFire,06/02/2024\n",
         "column 'datetime' has unparseable value '06/02/2024' in data row 2"),
        (b"incident_type,datetime\nFire,2024-06-01 10:00:00+00:00\nFire,2024-06-01 10:00:00-05:00\n",
         "column 'datetime' could not be parsed: Mixed timezones detected. Pass utc=True in to_datetime "
         "or tz='UTC' in DatetimeIndex to convert to a common timezone."),
    ],
)
def test_process_incidents_bad_csv_returns_400_naming_the_row(client, auth_headers, body, detail):
    r = client.post("/api/incidents/process-incidents", headers={**auth_headers, "Content-Type": "text/csv"},
                    content=body)
    assert r.status_code == 400
    assert r.json()["detail"] == detail


def test_process_incidents_accepts_mixed_datetime_formats(client, auth_headers):
    r = client.post("/api/incidents/process-incidents", headers={**auth_headers, "Content-Type": "text/csv"},
                    content=b"incident_type,datetime\nFire,2024-06-01 10:00:00\nFire,2024-06-01\n")
    assert r.status_code == 200, r.text
    assert r.json()["total_incidents"] == 2


def test_get_incidents_missing_source_returns_500_naming_it(client, auth_headers, monkeypatch, tmp_path):
    from backend.routes import incidents as incidents_route

    monkeypatch.setattr(incidents_route, "DATA_DIR", tmp_path)
    r = client.post("/api/incidents/get-incidents", headers=auth_headers, json={
        "model_id": "historical_incidents",
        "filters": {"date_range": {"start": "2024-06-01", "end": "2024-06-02"}, "incident_type": "fire"},
    })
    assert r.status_code == 500
    assert str(tmp_path / "incidents_export_apparatus_fire.csv") in r.json()["detail"]


def test_register_password_over_72_bytes_rejected():
    with pytest.raises(ValidationError, match="password must be at most 72 bytes in UTF-8"):
        RegisterRequest(username="alice", password="é" * 37)  # 74 bytes, 37 characters


def test_register_race_returns_409(client, monkeypatch):
    from backend.routes import auth as auth_route

    client.post("/auth/register", json={"username": "racer", "password": "password123"})
    monkeypatch.setattr(auth_route.crud, "get_user", lambda db, name: None)
    r = client.post("/auth/register", json={"username": "racer", "password": "password123"})
    assert r.status_code == 409
    assert r.json()["detail"] == "User already exists"


def test_expired_token_says_token_expired(client):
    past = datetime.now(timezone.utc) - timedelta(hours=2)
    token = jwt.encode({"sub": "1", "exp": past, "iat": past}, auth_svc.settings.SECRET_KEY,
                       algorithm=auth_svc.ALGORITHM)
    r = client.get("/api/jobs", headers={"Authorization": f"Bearer {token}"})
    assert r.status_code == 401
    assert r.json()["detail"] == "Token expired"


def test_token_for_deleted_user_says_user_no_longer_exists(client):
    r = client.get("/api/jobs", headers={"Authorization": f"Bearer {auth_svc.create_token(424242)}"})
    assert r.status_code == 401
    assert r.json()["detail"] == "User no longer exists"


# ---------- engine ----------

def test_synthetic_zero_incidents_raises_and_caches_nothing(monkeypatch, tmp_path):
    import engine.incidents_variants as variants

    monkeypatch.setattr(variants, "predict_incidents", lambda *a, **k: pd.DataFrame())
    cfg = SimConfig.model_validate(sim_config(
        models={"incident": "synthetic_incidents"},
        date_range={"start_date": "2025-01-01", "end_date": "2025-01-02"},
    ))
    with pytest.raises(ValueError, match=r"synthetic generator produced 0 incidents for 2025-01-01\.\.2025-01-02"):
        simulation._create_synthetic_incidents(cfg, tmp_path)
    assert not list(tmp_path.rglob("*.csv"))


def test_zero_incident_file_fails_the_run(monkeypatch, tmp_path):
    empty = tmp_path / "incidents.csv"
    empty.write_text(HISTORICAL_FIRE_CSV.splitlines()[0] + "\n")
    monkeypatch.setattr(simulation, "get_or_create_historical_incidents", lambda *a: str(empty))
    cfg = SimConfig.model_validate(sim_config())
    result = asyncio.run(simulation.run_simulation_internal(cfg, tmp_path, tmp_path, tmp_path))
    assert result == {"status": "error", "error": f"ValueError: {empty} holds 0 incidents"}


def test_stations_csv_rejects_apparatus_without_simulator_column(tmp_path):
    stations = [{"id": "7", "name": "S7", "lat": 36.1, "lon": -86.7, "apparatus": [{"type": "Ladder", "count": 1}]}]
    with pytest.raises(ValueError, match="station '7': apparatus type 'Ladder' has no simulator column"):
        simulation.create_stations_csv_from_payload(stations, tmp_path / "stations.csv")


def test_custom_roster_chiefs_reach_their_own_columns(tmp_path):
    stations = _stations(("0", 36.1, ENGINE + [{"type": "Suppression_Chief", "count": 2}]),
                         ("1", 36.2, ENGINE + [{"type": "EMS_Chief", "count": 3}]))
    cfg = SimConfig.model_validate(sim_config(station_data="custom_stations", stations=stations))
    out = tmp_path / "stations.csv"
    simulation.create_stations_csv_from_payload([s.model_dump() for s in cfg.stations], out)
    rows = pd.read_csv(out, dtype=str, keep_default_na=False)
    assert rows[["Suppression_Chief", "EMS_Chief"]].values.tolist() == [["2", ""], ["", "3"]]


def test_atomic_write_leaves_no_partial_file(tmp_path):
    target = tmp_path / "cache" / "out.csv"

    def writer(path: Path) -> None:
        path.write_text("half a file")
        raise OSError("disk full")

    with pytest.raises(OSError, match="disk full"):
        simulation.atomic_write(target, writer)
    assert list(target.parent.iterdir()) == []


STATION_REPORT_HEADER = "IncidentID,Time,TravelTimeToIncident,StationID,Type,IncidentLat,IncidentLon\n"


def test_empty_station_report_raises(tmp_path):
    report = tmp_path / "station_report.csv"
    report.write_text(STATION_REPORT_HEADER)
    with pytest.raises(ValueError, match="no rows; the simulator dispatched nothing"):
        summarize_station_report_as_json(str(report), str(tmp_path / "incident_report.csv"))


def test_nan_metric_raises_naming_the_field(tmp_path):
    station = tmp_path / "station_report.csv"
    station.write_text(STATION_REPORT_HEADER + "0,2024-06-01 10:00:00,,S1,Engine,36.1,-86.7\n")
    incidents = tmp_path / "incident_report.csv"
    incidents.write_text("IncidentIndex,Resolved\n0,2024-06-01 11:00:00\n")
    with pytest.raises(ValueError, match="travel_time_mean is nan; expected a finite number"):
        summarize_station_report_as_json(str(station), str(incidents))


# ---------- logging ----------

def test_setup_logging_format_and_uvicorn_access_level(monkeypatch):
    try:
        setup_logging()
        assert logging.getLogger().handlers[0].formatter._fmt == LOG_FORMAT
        expected = logging.DEBUG if config.LOG_LEVEL == "debug" else logging.WARNING
        assert logging.getLogger("uvicorn.access").level == expected
        monkeypatch.setattr(config, "LOG_LEVEL", "debug")
        setup_logging()
        assert logging.getLogger("uvicorn.access").level == logging.DEBUG
        assert logging.getLogger().level == logging.DEBUG
    finally:
        monkeypatch.undo()
        setup_logging()
