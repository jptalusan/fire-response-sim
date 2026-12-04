"""FastAPI application entrypoint."""

import logging
import time

from core.logging_setup import setup_logging

setup_logging()

from fastapi import FastAPI, Request  # noqa: E402
from fastapi.middleware.cors import CORSMiddleware  # noqa: E402
from starlette.responses import Response  # noqa: E402

import core.config as core_config  # noqa: E402
from backend.config import ensure_runtime_dirs, settings  # noqa: E402
from core.inputs import missing_ui_files, startup_missing  # noqa: E402
from backend.routes import auth, incidents, jobs, stations, system  # noqa: E402
from db.models import Base  # noqa: E402
from db.session import engine as db_engine, ensure_schema_migrations  # noqa: E402

logger = logging.getLogger("fire_response")

app = FastAPI(
    title="FIRE_response",
    version="0.1.0",
    openapi_url="/api/v1/openapi.json",
)

# CORS — origins come from CORS_ALLOWED_ORIGINS (.env). With credentials enabled
# the spec forbids '*'; if you set CORS_ALLOWED_ORIGINS=* we disable credentials
# automatically so the middleware still works.
_allow_credentials = settings.CORS_ALLOWED_ORIGINS != ["*"]
app.add_middleware(
    CORSMiddleware,
    allow_origins=settings.CORS_ALLOWED_ORIGINS,
    allow_credentials=_allow_credentials,
    allow_methods=["*"],
    allow_headers=["*"],
)


@app.middleware("http")
async def add_process_time_header(request: Request, call_next) -> Response:
    start = time.time()
    response = await call_next(request)
    elapsed = time.time() - start
    response.headers["X-Process-Time"] = f"{elapsed:.4f}"
    if request.url.path != "/health":
        logger.debug("%s %s -> %s in %.4fs", request.method, request.url.path, response.status_code, elapsed)
    return response


# Public routes
app.include_router(system.router, tags=["system"])
app.include_router(auth.router, prefix="/auth", tags=["auth"])

# API v1. Simulations run through the async job queue (/api/jobs); the old
# synchronous /api/engine routes were removed in favor of it.
app.include_router(jobs.router, prefix="/api/jobs", tags=["jobs"])
app.include_router(incidents.router, prefix="/api/incidents", tags=["incidents"])
app.include_router(stations.router, prefix="/api/stations", tags=["stations"])


@app.on_event("startup")
def on_startup() -> None:
    # STORAGE_ROOT and LOGS_DIR may not exist on a fresh host; create them
    # before checking they are writable.
    ensure_runtime_dirs()
    problems = startup_missing()
    if problems:
        raise RuntimeError("startup check failed: " + "; ".join(problems))
    for path in missing_ui_files():
        logger.warning("UI data file %s is missing; the map will lack it", path)
    logger.info(
        "API starting: DATA_DIR=%s LOGS_DIR=%s STORAGE_ROOT=%s SIMULATOR_BINARY=%s OSRM=%s:%s LOG_LEVEL=%s",
        core_config.DATA_DIR, core_config.LOGS_DIR, core_config.STORAGE_ROOT,
        core_config.SIMULATOR_BINARY, core_config.OSRM_HOST, core_config.OSRM_PORT, core_config.LOG_LEVEL,
    )
    logger.debug("Creating database tables if missing.")
    Base.metadata.create_all(bind=db_engine)
    ensure_schema_migrations()  # additive column upgrades for older DBs
