"""Worker entrypoint. Polls DB for pending jobs and processes them."""

from core.logging_setup import setup_logging

setup_logging()

import logging  # noqa: E402
import os  # noqa: E402
import signal  # noqa: E402
import socket  # noqa: E402
import time  # noqa: E402

from sqlalchemy import text  # noqa: E402

import core.config as core_config  # noqa: E402
from backend.config import ensure_runtime_dirs, settings  # noqa: E402
from core.inputs import startup_missing  # noqa: E402
from db import crud  # noqa: E402
from db.models import Base  # noqa: E402
from db.session import SessionLocal, engine, ensure_schema_migrations  # noqa: E402
from worker import processor  # noqa: E402
from worker.processor import JOB_TIMEOUT_SEC, process_job  # noqa: E402
from worker.runner import claim_job  # noqa: E402

logger = logging.getLogger("worker")

WORKER_ID = f"{socket.gethostname()}-{os.getpid()}"
POLL_INTERVAL_SEC = core_config.positive_float("WORKER_POLL_INTERVAL", 1.0)
# A running job older than this is considered orphaned (a live one can't exceed
# its own timeout). Job timeout + 60s grace.
RUNNING_GRACE_SEC = JOB_TIMEOUT_SEC + 60


def wait_for_database(retries: int = 60, delay: float = 1.0) -> None:
    for attempt in range(1, retries + 1):
        try:
            with engine.connect() as conn:
                conn.execute(text("SELECT 1"))
            return
        except Exception as exc:
            logger.warning(f"Database not ready ({attempt}/{retries}): {exc}")
            time.sleep(delay)
    raise RuntimeError("Database did not become ready in time")


def _on_sigterm(signum, _frame) -> None:
    logger.warning("worker got signal %s; stopping the running job and exiting", signum)
    processor.STOP_EVENT.set()


def run_worker() -> None:
    ensure_runtime_dirs()       # storage/, logs/ are gitignored — create if missing
    problems = startup_missing()
    if problems:
        raise RuntimeError("startup check failed: " + "; ".join(problems))
    logger.info(
        "Worker %s starting: DATA_DIR=%s LOGS_DIR=%s STORAGE_ROOT=%s SIMULATOR_BINARY=%s OSRM=%s:%s "
        "LOG_LEVEL=%s MAX_ATTEMPTS=%s JOB_TIMEOUT_SEC=%s POLL_INTERVAL_SEC=%s",
        WORKER_ID, core_config.DATA_DIR, core_config.LOGS_DIR, core_config.STORAGE_ROOT,
        core_config.SIMULATOR_BINARY, core_config.OSRM_HOST, core_config.OSRM_PORT, core_config.LOG_LEVEL,
        settings.MAX_ATTEMPTS, JOB_TIMEOUT_SEC, POLL_INTERVAL_SEC,
    )
    signal.signal(signal.SIGTERM, _on_sigterm)
    wait_for_database()
    Base.metadata.create_all(bind=engine)
    ensure_schema_migrations()
    db = SessionLocal()
    try:
        orphaned = crud.fail_orphaned_running_jobs(db, "worker restarted while job was running")
    finally:
        db.close()
    if orphaned:
        logger.warning("Failed %d job(s) left running by a previous worker.", orphaned)

    while not processor.STOP_EVENT.is_set():
        db = SessionLocal()
        try:
            # Unblock the (globally serialized) queue if a crashed worker left a
            # job stuck 'running'. Grace = job timeout + 60s so we never reap a
            # job a live worker is legitimately still running.
            reaped = crud.reap_stale_running(db, RUNNING_GRACE_SEC)
            if reaped:
                logger.warning(f"Reaped {reaped} stale running job(s).")

            job = claim_job(db, WORKER_ID)
            if job is None:
                processor.STOP_EVENT.wait(POLL_INTERVAL_SEC)
                continue
            process_job(db, job)
        except Exception as exc:  # never let the loop die
            logger.exception(f"Worker tick failed: {exc}")
            processor.STOP_EVENT.wait(POLL_INTERVAL_SEC)
        finally:
            db.close()
    logger.info("Worker %s stopped.", WORKER_ID)


if __name__ == "__main__":
    run_worker()
