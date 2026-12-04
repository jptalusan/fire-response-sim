"""Job processing: dispatch by kind, run via Simulator, persist outputs.

The Simulator is injected as a factory (`sim_factory`) so callers (the worker
loop, the tests) decide which concrete implementation runs — no monkey-patching
of module globals.
"""

import asyncio
import logging
import socket
import threading
import time
from pathlib import Path
from typing import Callable, Optional

from sqlalchemy.exc import OperationalError
from sqlalchemy.orm import Session

import core.config as constants
from backend.routes.jobs import _leg_progress
from backend.schemas.sim import ComparisonPayload, SimConfig, parse_payload
from backend.services.simulator import (
    Simulator,
    SimulatorRunRequest,
    default_simulator,
    run_parallel,
)
from core.inputs import missing_inputs
from db import crud
from db.models import Job
from db.session import SessionLocal
from db.storage import LocalStorage
from engine.simulation import calculate_comparison_stats

logger = logging.getLogger("worker.processor")

# Hard cap on a single job. A non-terminating run (e.g. a station config that
# can't resolve incidents) is cancelled instead of hanging the worker forever.
JOB_TIMEOUT_SEC = constants.positive_float("JOB_TIMEOUT_SEC", 3600.0)

# How often the cancel watchdog polls the DB for the cancel flag, in seconds.
# Configurable for tests (which want sub-second responsiveness).
CANCEL_POLL_SEC = constants.positive_float("CANCEL_POLL_SEC", 2.0)

# The watchdog fails the job after this many DB errors in a row.
MAX_WATCH_DB_ERRORS = 5

OSRM_CONNECT_TIMEOUT_SEC = 2.0

# Set by the worker's SIGTERM handler. The watchdog stops the running job and
# the worker loop exits.
STOP_EVENT = threading.Event()


SimFactory = Callable[[], Simulator]
Preflight = Callable[[SimConfig], None]


def run_preflight(config: SimConfig) -> None:
    """Fail before launching the simulator when a data file is missing or OSRM
    is unreachable. OSRM is checked for every travel-time model because the
    simulator's own health check needs it."""
    missing = missing_inputs(config)
    if missing:
        raise FileNotFoundError("missing data files: " + ", ".join(str(p) for p in missing))
    host, port = constants.OSRM_HOST, constants.OSRM_PORT
    try:
        with socket.create_connection((host, port), timeout=OSRM_CONNECT_TIMEOUT_SEC):
            pass
    except OSError as exc:
        raise ConnectionError(f"OSRM unreachable at {host}:{port}: {exc}") from exc


# ---------------------------------------------------------------------------
# Public API
# ---------------------------------------------------------------------------

def process_job(
    db: Session,
    job: Job,
    *,
    sim_factory: SimFactory = default_simulator,
    timeout_sec: float = JOB_TIMEOUT_SEC,
    cancel_poll_sec: float = CANCEL_POLL_SEC,
    logs_root: Optional[Path] = None,
    preflight: Preflight = run_preflight,
) -> None:
    """Run a single job to completion (or failure). Updates the DB row in-place.

    All collaborators (sim, timeout, poll cadence, logs root, preflight) are
    injected so tests don't have to reach in and patch module globals.
    """
    started = time.monotonic()
    root = Path(logs_root) if logs_root is not None else constants.LOGS_DIR
    job_dir = root / f"job_{job.id}"
    try:
        parsed = parse_payload(job.kind, job.payload)
        configs = _configs(parsed)
        _log_start(job, configs)
        for config in configs:
            preflight(config)
        coro = _dispatch(job, parsed, sim_factory(), job_dir)
        result = asyncio.run(_run_with_timeout_and_cancel(coro, job.id, timeout_sec, cancel_poll_sec))

        if isinstance(result, dict):
            result["duration_seconds"] = round(time.monotonic() - started, 2)

        sim_error = _extract_sim_error(result, job_dir.name)
        if sim_error:
            _fail(db, job, started, sim_error)
            return

        _persist_outputs(job.id, result)
        crud.mark_job_done(db, job.id, result)
        logger.info("job %s done in %.1fs", job.id, time.monotonic() - started)
    except _CancelledByUser:
        _fail(db, job, started, "Cancelled by user.")
    except _WorkerStopping:
        _fail(db, job, started, "worker stopped (SIGTERM)")
    except _JobTimeout:
        processed = sum(_leg_progress(d)["processed"] for d in _leg_dirs(job, job_dir))
        _fail(db, job, started, (
            f"Job exceeded the {timeout_sec:.0f}s limit and was cancelled after {processed} "
            "incidents were processed. This usually means the simulation can't terminate, e.g. a "
            "station configuration with no apparatus able to resolve some incident types "
            "(check that fire incidents have an Engine, EMS have a Medic)."
        ))
    except Exception as exc:
        logger.exception("job %s raised", job.id)
        _fail(db, job, started, f"{type(exc).__name__}: {exc}")


# ---------------------------------------------------------------------------
# Internals
# ---------------------------------------------------------------------------

class _CancelledByUser(Exception):
    """Raised by the watchdog when a user has requested cancellation."""


class _WorkerStopping(Exception):
    """Raised by the watchdog when STOP_EVENT is set (the worker got SIGTERM)."""


class _JobTimeout(Exception):
    """Raised when the job runs past its time limit."""


def _fail(db: Session, job: Job, started: float, error: str) -> None:
    logger.error("job %s failed after %.1fs: %s", job.id, time.monotonic() - started, error)
    db.rollback()
    crud.mark_job_failed(db, job.id, error)


def _configs(parsed: "SimConfig | ComparisonPayload") -> list[SimConfig]:
    return [parsed.baseline, parsed.newConfig] if isinstance(parsed, ComparisonPayload) else [parsed]


def _leg_dirs(job: Job, job_dir: Path) -> list[Path]:
    if job.kind == "run-comparison":
        return [job_dir / "baseline", job_dir / "newconfig"]
    return [job_dir]


def _log_start(job: Job, configs: list[SimConfig]) -> None:
    for i, c in enumerate(configs):
        logger.info(
            "job %s start kind=%s user=%s leg=%d policy=%s models=%s/%s/%s incident_type=%s dates=%s..%s stations=%s",
            job.id, job.kind, job.user_id, i, c.dispatch_policy, c.models.incident, c.models.travelTime,
            c.models.serviceTime, c.incident_type, c.date_range.start_date, c.date_range.end_date,
            "default" if c.stations is None else len(c.stations),
        )


def _dispatch(job: Job, parsed: "SimConfig | ComparisonPayload", sim: Simulator, job_dir: Path):
    if isinstance(parsed, ComparisonPayload):
        return _run_comparison(parsed, sim, job_dir)
    return _run_simulation(job, parsed, sim, job_dir)


async def _run_with_timeout_and_cancel(coro, job_id: int, timeout_sec: float, poll_sec: float):
    """Race the work against (a) a per-job timeout and (b) a cancellation watchdog.

    The watchdog opens its OWN DB session each tick (the main one belongs to the
    worker loop). If the user requests cancellation, the watchdog raises
    `_CancelledByUser` and the work task is cancelled — `run_simulation_internal`
    handles `asyncio.CancelledError` by killing the C++ child process.
    """
    work_task = asyncio.create_task(coro, name=f"job-{job_id}-work")
    watch_task = asyncio.create_task(_watch_cancel(job_id, poll_sec), name=f"job-{job_id}-watch")

    try:
        done, _pending = await asyncio.wait(
            {work_task, watch_task},
            timeout=timeout_sec,
            return_when=asyncio.FIRST_COMPLETED,
        )
        if not done:
            raise _JobTimeout()
        if watch_task in done:
            # Watchdog fired (cancel, stop, or DB errors): re-raise its exception.
            watch_task.result()
            raise RuntimeError("cancel watchdog returned without raising")
        return work_task.result()
    finally:
        for t in (work_task, watch_task):
            if not t.done():
                t.cancel()
                try:
                    await t
                except (asyncio.CancelledError, Exception):
                    pass


async def _watch_cancel(job_id: int, poll_sec: float) -> None:
    """Poll the DB for cancel_requested and STOP_EVENT. Raise _CancelledByUser or
    _WorkerStopping when seen. A DB error is tolerated MAX_WATCH_DB_ERRORS - 1
    times in a row; the next one is raised."""
    errors = 0
    while True:
        await asyncio.sleep(poll_sec)
        if STOP_EVENT.is_set():
            raise _WorkerStopping()
        db = SessionLocal()
        try:
            cancelled = crud.is_cancel_requested(db, job_id)
            errors = 0
        except OperationalError as exc:
            errors += 1
            logger.warning("job %s cancel poll failed (%d/%d): %s", job_id, errors, MAX_WATCH_DB_ERRORS, exc)
            if errors >= MAX_WATCH_DB_ERRORS:
                raise
            continue
        finally:
            db.close()
        if cancelled:
            raise _CancelledByUser()


def _extract_sim_error(result, run_name: str) -> Optional[str]:
    """Pick out the error message(s) from a simulator/comparison result, if any,
    each prefixed with its leg (decision 30).

    A comparison reports every failed leg. A single run uses `run_name`, its job folder name (job_<id>).
    """
    if not isinstance(result, dict):
        return None
    legs = [
        f"{leg}: {sub.get('error') or 'status=error'}"
        for leg in ("baseline", "newConfig")
        if isinstance(sub := result.get(leg), dict) and sub.get("status") == "error"
    ]
    if legs:
        return "; ".join(legs)
    if result.get("status") == "error":
        return f"{run_name}: {result.get('error') or 'Simulation returned status=error with no message'}"
    return None


async def _run_simulation(job: Job, config: SimConfig, sim: Simulator, logs_dir: Path) -> dict:
    logs_dir.mkdir(parents=True, exist_ok=True)
    res = await sim.run(
        SimulatorRunRequest(
            config=config,
            data_dir=constants.DATA_DIR,
            logs_dir=logs_dir,
            models_dir=constants.DATA_DIR / "models",
            config_name=f"job_{job.id}",
        )
    )
    return res.raw


async def _run_comparison(payload: ComparisonPayload, sim: Simulator, job_dir: Path) -> dict:
    b_dir, n_dir = job_dir / "baseline", job_dir / "newconfig"
    b_dir.mkdir(parents=True, exist_ok=True)
    n_dir.mkdir(parents=True, exist_ok=True)
    baseline_res, new_res = await run_parallel(
        sim,
        SimulatorRunRequest(config=payload.baseline, data_dir=constants.DATA_DIR, logs_dir=b_dir, models_dir=constants.DATA_DIR / "models", config_name="baseline"),
        SimulatorRunRequest(config=payload.newConfig, data_dir=constants.DATA_DIR, logs_dir=n_dir, models_dir=constants.DATA_DIR / "models", config_name="newconfig"),
    )
    comparison = calculate_comparison_stats(baseline_res.raw, new_res.raw)
    return {
        "status": "success" if (baseline_res.succeeded and new_res.succeeded) else "error",
        "baseline": baseline_res.raw,
        "newConfig": new_res.raw,
        "comparison": comparison,
    }


def _persist_outputs(job_id: int, result: dict) -> None:
    """Copy any file paths referenced in result into job's storage/output/ dir."""
    LocalStorage.mkdirs(job_id)
    candidates: list[Path] = []
    for key in ("REPORT_CSV_PATH", "STATION_REPORT_CSV_PATH", "EMS_TRANSPORT_REPORT_PATH"):
        p = result.get(key)
        if isinstance(p, str):
            candidates.append(Path(p))
    if candidates:
        LocalStorage.copy_outputs(job_id, candidates)
