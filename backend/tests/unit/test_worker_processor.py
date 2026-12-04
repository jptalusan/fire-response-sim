"""Unit tests for worker.processor and worker.runner.

No monkey-patching: the Simulator, timeout, watchdog cadence, and logs root are
all injected into `process_job` so each test wires its own fakes.
"""

import asyncio


from backend.services import simulator as sim_mod
from db import crud
from worker import runner as runner_mod
from worker.processor import process_job

from tests.payloads import comparison, sim_config


# ---------- fakes ----------

class _FakeSim(sim_mod.Simulator):
    def __init__(self, raw):
        self.raw = raw
        self.calls = []

    async def run(self, req):
        self.calls.append(req)
        return sim_mod.SimulatorRunResult(status=self.raw.get("status", "error"), raw=self.raw)


class _HangingSim(sim_mod.Simulator):
    async def run(self, req):
        await asyncio.sleep(60)  # never finishes within the test timeout
        return sim_mod.SimulatorRunResult(status="success", raw={})


class _ExplodingSim(sim_mod.Simulator):
    async def run(self, req):
        raise RuntimeError("sim blew up")


def _mkjob(db, kind, payload):
    u = crud.create_user(db, f"wp_{kind}_{id(payload)}", "h")
    return crud.create_job(db, user_id=u.id, kind=kind, payload=payload)


def _no_preflight(config):
    """The fakes need no data files and no OSRM."""


# ---------- process_job: run-simulation ----------

def test_process_job_run_simulation_marks_done(db_session, tmp_path):
    fake = _FakeSim({"status": "success", "total_incidents": 5})
    job = _mkjob(db_session, "run-simulation", sim_config())

    process_job(db_session, job, sim_factory=lambda: fake, logs_root=tmp_path, preflight=_no_preflight)

    refreshed = crud.get_job(db_session, job.id)
    assert refreshed.status == "done"
    assert refreshed.result["total_incidents"] == 5
    assert isinstance(refreshed.result.get("duration_seconds"), (int, float))


def test_process_job_passes_parsed_config_and_leg_dir(db_session, tmp_path):
    fake = _FakeSim({"status": "success"})
    job = _mkjob(db_session, "run-simulation", sim_config(seed=9))
    process_job(db_session, job, sim_factory=lambda: fake, logs_root=tmp_path, preflight=_no_preflight)
    assert crud.get_job(db_session, job.id).status == "done"
    req = fake.calls[0]
    assert req.config.seed == 9
    assert req.logs_dir == tmp_path / f"job_{job.id}" and req.logs_dir.is_dir()


# ---------- process_job: run-comparison ----------

def test_process_job_run_comparison_stores_all_legs(db_session, tmp_path):
    fake = _FakeSim({"status": "success", "average_response_time": 4.0, "coverage_percent": 90.0, "P90_continuous": 8.0})
    job = _mkjob(db_session, "run-comparison", comparison())

    process_job(db_session, job, sim_factory=lambda: fake, logs_root=tmp_path, preflight=_no_preflight)

    result = crud.get_job(db_session, job.id).result
    assert result["status"] == "success"
    assert "baseline" in result and "newConfig" in result
    assert "comparison" in result and "overall_metrics" in result["comparison"]
    assert len(fake.calls) == 2  # both legs ran


def test_process_job_marks_failed_when_sim_returns_error_status(db_session, tmp_path):
    """A simulator returning {"status":"error", ...} must fail the job, not silently mark it done.

    Regression test: previously the worker called mark_job_done unconditionally,
    so a missing data file surfaced as a "successful" job with no result.
    """
    fake = _FakeSim({"status": "error", "error": "boom"})
    job = _mkjob(db_session, "run-comparison", comparison())
    process_job(db_session, job, sim_factory=lambda: fake, logs_root=tmp_path, preflight=_no_preflight)
    refreshed = crud.get_job(db_session, job.id)
    assert refreshed.status == "failed"
    assert "boom" in (refreshed.error or "")


# ---------- process_job: error paths ----------

def test_process_job_unknown_kind_fails(db_session, tmp_path):
    job = _mkjob(db_session, "bogus-kind", {})
    process_job(db_session, job, sim_factory=lambda: _FakeSim({"status": "success"}), logs_root=tmp_path, preflight=_no_preflight)
    refreshed = crud.get_job(db_session, job.id)
    assert refreshed.status == "failed"
    assert refreshed.error == "ValueError: unknown job kind 'bogus-kind'"


def test_process_job_sim_exception_marks_failed(db_session, tmp_path):
    job = _mkjob(db_session, "run-simulation", sim_config())
    process_job(db_session, job, sim_factory=lambda: _ExplodingSim(), logs_root=tmp_path, preflight=_no_preflight)
    refreshed = crud.get_job(db_session, job.id)
    assert refreshed.status == "failed"
    assert refreshed.error == "RuntimeError: sim blew up"


def test_process_job_timeout_marks_failed(db_session, tmp_path):
    """A hanging sim is cancelled at `timeout_sec` and the job fails fast."""
    job = _mkjob(db_session, "run-simulation", sim_config())
    process_job(
        db_session, job,
        sim_factory=lambda: _HangingSim(),
        timeout_sec=0.2,
        cancel_poll_sec=5.0,   # large so the timeout, not the watchdog, fires
        logs_root=tmp_path,
        preflight=_no_preflight,
    )
    refreshed = crud.get_job(db_session, job.id)
    assert refreshed.status == "failed"
    assert "limit and was cancelled after 0 incidents were processed" in refreshed.error


# ---------- runner.claim_job ----------

def test_runner_claim_job_delegates_to_crud(db_session):
    out = runner_mod.claim_job(db_session, "worker-x")
    # No pending jobs -> None is the contract.
    assert out is None
