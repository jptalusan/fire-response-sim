"""Job-queue endpoints (queued simulation runs)."""

import json
import logging
from pathlib import Path
from typing import Optional

from fastapi import APIRouter, Depends, HTTPException, Query, status
from pydantic import ValidationError
from sqlalchemy.orm import Session

import core.config as constants
from backend.schemas.sim import (
    ComparisonPayload,
    JobProgress,
    JobResponse,
    JobSubmitRequest,
    QueueStatus,
    parse_payload,
)
from core.inputs import firebeats_roster_error, missing_inputs, stations_outside_bounds_error
from backend.services.auth import get_current_user
from db import crud
from db.session import get_db

router = APIRouter()
logger = logging.getLogger(__name__)

# Per-job working dir written by the worker (see worker/processor.py).
JOBS_LOG_ROOT = constants.LOGS_DIR

# A simulator logs one of these per incident as it enters the run.
_PROCESSED_MARKER = "is reported"


def _leg_progress(leg_dir: Path) -> dict:
    """Read a single simulation leg's progress from its sim.log + progress.json."""
    total = 0
    pj = leg_dir / "progress.json"
    if pj.exists():
        try:
            total = int(json.loads(pj.read_text()).get("total", 0))
        except (OSError, ValueError) as exc:
            logger.warning("cannot read job progress file %s: %s", pj, exc)
            total = 0
    processed = 0
    log = leg_dir / "sim.log"
    if log.exists():
        try:
            with open(log, "r", errors="ignore") as f:
                processed = sum(1 for line in f if _PROCESSED_MARKER in line)
        except OSError as exc:
            logger.warning("cannot read simulator log %s: %s", log, exc)
            processed = 0
    # Don't let a noisy log report more than the known total.
    if total:
        processed = min(processed, total)
    return {"processed": processed, "total": total}


def _job_progress(job) -> dict:
    """Aggregate progress across a job's legs (1 for run-simulation, 2 for comparison)."""
    base = JOBS_LOG_ROOT / f"job_{job.id}"
    if job.kind == "run-comparison":
        legs = {"baseline": _leg_progress(base / "baseline"), "newConfig": _leg_progress(base / "newconfig")}
    else:
        legs = {"simulation": _leg_progress(base)}
    processed = sum(leg["processed"] for leg in legs.values())
    total = sum(leg["total"] for leg in legs.values())
    percent = round(100.0 * processed / total, 1) if total else 0.0
    return {
        "job_id": job.id,
        "status": job.status,
        "processed": processed,
        "total": total,
        "percent": percent,
        "legs": legs,
    }


def _duration_seconds(job) -> Optional[float]:
    if job.started_at and job.finished_at:
        # SQLite has no tz type: ORM-written timestamps read back naive, but a
        # manual update can land an aware value. Drop tzinfo on both so a mixed
        # pair can't raise "can't subtract offset-naive and offset-aware".
        start = job.started_at.replace(tzinfo=None)
        finish = job.finished_at.replace(tzinfo=None)
        return round((finish - start).total_seconds(), 2)
    return None


def _serialize(job, queue_position: Optional[int] = None) -> JobResponse:
    return JobResponse(
        id=job.id,
        user_id=job.user_id,
        kind=job.kind,
        status=job.status,
        payload=job.payload,
        result=job.result,
        error=job.error,
        attempts=job.attempts or 0,
        created_at=job.created_at,
        started_at=job.started_at,
        finished_at=job.finished_at,
        duration_seconds=_duration_seconds(job),
        queue_position=queue_position,
    )


@router.post("", response_model=JobResponse, status_code=status.HTTP_201_CREATED)
def submit(
    body: JobSubmitRequest,
    user_id: int = Depends(get_current_user),
    db: Session = Depends(get_db),
):
    """Submit a simulation job to the queue.

    Returns immediately with a job in `pending` status — a background worker picks
    it up. Poll `GET /api/jobs/{id}` until `status` is `done` or `failed`, and
    `GET /api/jobs/{id}/progress` for live incident progress.

    Payload by kind:
    - **run-simulation** — `payload` is a SimConfig (models, date_range,
      incident_type, dispatch_policy, station_data, optional custom stations).
    - **run-comparison** — `payload` is `{baseline: SimConfig, newConfig: SimConfig}`;
      both run in parallel and the result includes a per-metric diff.

    See the request examples for full bodies. The payload is validated here:
    an unknown field, a bad value, a FIREBEATS run with a non-default roster or
    a missing data file returns 422 with the reason in `detail`.
    """
    try:
        parsed = parse_payload(body.kind, body.payload)
    except ValidationError as e:
        raise HTTPException(
            status_code=status.HTTP_422_UNPROCESSABLE_ENTITY,
            detail=json.loads(e.json(include_url=False, include_context=False)),
        ) from e
    configs = [parsed.baseline, parsed.newConfig] if isinstance(parsed, ComparisonPayload) else [parsed]
    for config in configs:
        roster_error = firebeats_roster_error(config)
        if roster_error:
            raise HTTPException(status_code=status.HTTP_422_UNPROCESSABLE_ENTITY, detail=roster_error)
    missing = sorted({str(p) for config in configs for p in missing_inputs(config)})
    if missing:
        raise HTTPException(
            status_code=status.HTTP_422_UNPROCESSABLE_ENTITY,
            detail="missing data files: " + ", ".join(missing),
        )
    for config in configs:
        bounds_error = stations_outside_bounds_error(config)
        if bounds_error:
            raise HTTPException(status_code=status.HTTP_422_UNPROCESSABLE_ENTITY, detail=bounds_error)
    job = crud.create_job(
        db, user_id=user_id, kind=body.kind, payload=parsed.model_dump(mode="json"), priority=body.priority
    )
    logger.debug("job %s submitted by user %s (kind=%s)", job.id, user_id, body.kind)
    return _serialize(job, queue_position=crud.queue_position(db, job.id))


@router.get("", response_model=list[JobResponse])
def list_all(
    user_id: int = Depends(get_current_user),
    db: Session = Depends(get_db),
    compact: bool = Query(
        False,
        description="If true, omit `payload` and `result` (sets them to null). "
        "Useful for history lists where you don't want to load tens of KB per row.",
    ),
):
    """List the authenticated user's jobs, newest first.

    Each row carries its config (`payload`), `result` once done,
    `duration_seconds`, and timestamps. Pass `?compact=true` to drop the
    `payload` and `result` blobs.
    """
    jobs = crud.list_jobs(db, user_id=user_id)
    positions = {jid: i + 1 for i, jid in enumerate(crud._pending_queue_ids(db))}
    out = [_serialize(j, queue_position=positions.get(j.id)) for j in jobs]
    if compact:
        for r in out:
            r.payload = None
            r.result = None
    return out


# Declared before /{job_id} so "queue" isn't captured as a job id.
@router.get("/queue/status", response_model=QueueStatus)
def queue_status(user_id: int = Depends(get_current_user), db: Session = Depends(get_db)):
    """Queue snapshot: pending/running counts across all users, your counts, and
    your earliest job's 1-based position in the global queue."""
    return QueueStatus(**crud.queue_status(db, user_id))


@router.post("/{job_id}/cancel", status_code=status.HTTP_202_ACCEPTED)
def cancel(
    job_id: int,
    user_id: int = Depends(get_current_user),
    db: Session = Depends(get_db),
) -> dict:
    """Cancel a pending or running job owned by the caller.

    Outcomes (returned in `result`):

    - `cancelled_pending` — job was pending; status flipped to `failed` immediately.
    - `cancel_requested` — job was running; the worker's watchdog will stop it
      within a few seconds.
    - `already_terminal` — job is already `done` or `failed`; nothing to do (still 202, like every cancel answer).

    Returns 404 if the job doesn't exist or isn't yours.
    """
    outcome = crud.request_cancel(db, job_id=job_id, user_id=user_id)
    if outcome == "not_found":
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Job not found")
    job = crud.get_job(db, job_id)
    return {
        "result": outcome,
        "job": _serialize(job, queue_position=crud.queue_position(db, job.id)).model_dump(),
    }


@router.get("/{job_id}/progress", response_model=JobProgress)
def progress(
    job_id: int,
    user_id: int = Depends(get_current_user),
    db: Session = Depends(get_db),
):
    """Live progress for a job: incidents processed / total and percent, derived
    from the simulator log. For comparisons, `legs` breaks it down per side.

    Note: progress tracks incidents *reported* (which fills early); the `status`
    field remains the source of truth for completion.
    """
    job = crud.get_job(db, job_id)
    if not job or job.user_id != user_id:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Job not found")
    return _job_progress(job)


@router.get("/{job_id}", response_model=JobResponse)
def get_one(
    job_id: int,
    user_id: int = Depends(get_current_user),
    db: Session = Depends(get_db),
):
    """Fetch one job by id (must belong to the caller). `result` holds the full
    simulation output once `status='done'`; `error` explains a `failed` job."""
    job = crud.get_job(db, job_id)
    if not job or job.user_id != user_id:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="Job not found")
    return _serialize(job, queue_position=crud.queue_position(db, job.id))
