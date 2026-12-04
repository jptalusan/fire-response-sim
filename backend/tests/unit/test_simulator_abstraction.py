"""Unit tests for the Simulator abstraction."""


import pytest

from backend.services.simulator import (
    Simulator,
    SimulatorRunRequest,
    SimulatorRunResult,
    run_parallel,
)
from backend.schemas.sim import SimConfig
from tests.payloads import sim_config


class FakeSimulator(Simulator):
    def __init__(self, raw=None):
        self.calls: list[SimulatorRunRequest] = []
        self.raw = raw or {"status": "success", "total_incidents": 0}

    async def run(self, req: SimulatorRunRequest) -> SimulatorRunResult:
        self.calls.append(req)
        return SimulatorRunResult(status=self.raw["status"], raw=self.raw)


@pytest.mark.asyncio
async def test_simulator_run_returns_result(tmp_path):
    sim = FakeSimulator()
    req = SimulatorRunRequest(
        config=SimConfig.model_validate(sim_config()),
        data_dir=tmp_path,
        logs_dir=tmp_path / "logs",
        models_dir=tmp_path / "models",
    )
    res = await sim.run(req)
    assert res.succeeded
    assert sim.calls == [req]


@pytest.mark.asyncio
async def test_run_parallel_runs_both_legs(tmp_path):
    sim = FakeSimulator()
    a = SimulatorRunRequest(config=SimConfig.model_validate(sim_config(seed=1)), data_dir=tmp_path, logs_dir=tmp_path, models_dir=tmp_path)
    b = SimulatorRunRequest(config=SimConfig.model_validate(sim_config(seed=2)), data_dir=tmp_path, logs_dir=tmp_path, models_dir=tmp_path)
    ra, rb = await run_parallel(sim, a, b)
    assert ra.succeeded and rb.succeeded
    assert {c.config.seed for c in sim.calls} == {1, 2}


def test_failed_result_propagates():
    res = SimulatorRunResult(status="error", raw={"status": "error", "error": "x"})
    assert not res.succeeded
