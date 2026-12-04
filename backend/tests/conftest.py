"""Shared pytest fixtures. Uses an in-memory SQLite DB so the file DB is never touched."""

from __future__ import annotations

import os
import tempfile
from pathlib import Path
from typing import Iterator

import pytest

# core.config requires these and reads them at import, so they are set before
# any app module is imported. DATA_DIR is the real data bundle when present
# (tests that need it skip otherwise), else a stub tree with the files start-up
# checks for.
from tests.real_data import REAL_DATA_DIR, make_stub_data_dir, make_stub_simulator  # noqa: E402

_TEST_ROOT = Path(tempfile.mkdtemp(prefix="fire_response_tests_"))
# A file database, not :memory:: the in-memory one shares a single connection
# across threads, so the worker-thread tests saw each other's rollbacks.
os.environ.setdefault("DATABASE_URL", f"sqlite:///{_TEST_ROOT / 'test.db'}")
os.environ.setdefault("SECRET_KEY", "test-secret")
os.environ.setdefault("STORAGE_ROOT", str(_TEST_ROOT / "storage"))
os.environ.setdefault("LOGS_DIR", str(_TEST_ROOT / "logs"))
os.environ.setdefault("OSRM_HOST", "localhost")
os.environ.setdefault("OSRM_PORT", "5000")
os.environ.setdefault("SIMULATOR_BINARY", str(make_stub_simulator(_TEST_ROOT / "bin")))
if "DATA_DIR" not in os.environ:
    real = (REAL_DATA_DIR / "stations_with_apparatus.csv").is_file()
    os.environ["DATA_DIR"] = str(REAL_DATA_DIR if real else make_stub_data_dir(_TEST_ROOT / "data"))

from fastapi.testclient import TestClient  # noqa: E402

from backend.main import app  # noqa: E402
from db.models import Base  # noqa: E402
from db.session import SessionLocal, engine  # noqa: E402


@pytest.fixture(scope="session", autouse=True)
def _create_schema() -> Iterator[None]:
    Base.metadata.create_all(bind=engine)
    yield
    Base.metadata.drop_all(bind=engine)


@pytest.fixture(autouse=True)
def _truncate_tables() -> Iterator[None]:
    """Wipe every table between tests so the in-memory DB stays isolated."""
    yield
    with engine.begin() as conn:
        for table in reversed(Base.metadata.sorted_tables):
            conn.execute(table.delete())


@pytest.fixture
def db_session() -> Iterator:
    session = SessionLocal()
    try:
        yield session
    finally:
        session.rollback()
        session.close()


@pytest.fixture
def client() -> Iterator[TestClient]:
    with TestClient(app) as c:
        yield c


@pytest.fixture
def auth_token(client) -> str:
    client.post("/auth/register", json={"username": "alice", "password": "password123"})
    resp = client.post("/auth/login", json={"username": "alice", "password": "password123"})
    return resp.json()["access_token"]


@pytest.fixture
def auth_headers(auth_token) -> dict:
    return {"Authorization": f"Bearer {auth_token}"}
