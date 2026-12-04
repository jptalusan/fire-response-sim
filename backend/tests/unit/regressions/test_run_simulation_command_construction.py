"""Regression: FIREBEATS_MATRIX_PATH must point at the single shared
<DATA_DIR>/beats.bin input file, NOT at this run's per-job logs_dir.

Each job gets its own isolated logs_dir (so concurrent runs don't collide --
see the "Per-run isolated stations file" comment in engine/simulation.py),
but the firebeats matrix is expensive to build and must be shared/reused
across runs rather than rebuilt from scratch under a per-run path. The fix is in
engine/simulation.py's sim_config construction.

We patch asyncio.create_subprocess_exec (no real C++ simulator) and inspect
the argv it was invoked with.
"""

from __future__ import annotations

from pathlib import Path

import core.config as constants

from .conftest import arg_value, run_simulation_with_dirs, sim_config

# `captured_subprocess_call` fixture comes from tests/unit/regressions/conftest.py


async def test_firebeats_matrix_path_uses_shared_data_dir_not_per_run_logs_dir(
    tmp_path: Path, captured_subprocess_call
):
    config = sim_config()
    logs_dir = await run_simulation_with_dirs(tmp_path, config)

    argv = captured_subprocess_call["argv"]
    firebeats_path = arg_value(argv, "--FIREBEATS_MATRIX_PATH")

    expected = str(constants.DATA_DIR / "beats.bin")
    assert firebeats_path == expected, (
        f"FIREBEATS_MATRIX_PATH={firebeats_path!r} should be the shared {expected!r}, "
        f"not something under this run's per-job logs_dir ({logs_dir})"
    )
    assert str(logs_dir) not in firebeats_path


async def test_dispatch_policy_argument_reflects_config(tmp_path: Path, captured_subprocess_call):
    config = sim_config(dispatch_policy="nearest")
    await run_simulation_with_dirs(tmp_path, config)

    argv = captured_subprocess_call["argv"]
    assert arg_value(argv, "--DISPATCH_POLICY") == "NEAREST"


REMOVED_FLAGS = ("--OSRM_URL", "--DURATION_MATRIX_PATH", "--DISTANCE_MATRIX_PATH", "--MATRIX_CSV_PATH", "--PYTHON_PATH")


def _flag_names(argv) -> set[str]:
    return {a.split("=", 1)[0] for a in argv[1:]}


async def test_removed_flags_are_not_passed(tmp_path: Path, captured_subprocess_call):
    await run_simulation_with_dirs(tmp_path, sim_config())
    assert not _flag_names(captured_subprocess_call["argv"]) & set(REMOVED_FLAGS)


async def test_ems_off_passes_disable_ems_true_and_no_ems_files(tmp_path: Path, captured_subprocess_call):
    from core.inputs import EMS_STATS_FILES

    await run_simulation_with_dirs(tmp_path, sim_config(disable_ems=True))
    argv = captured_subprocess_call["argv"]
    assert arg_value(argv, "--DISABLE_EMS") == "true"
    assert not _flag_names(argv) & {f"--{k}" for k in EMS_STATS_FILES}


async def test_ems_on_passes_disable_ems_false_and_every_ems_file(tmp_path: Path, captured_subprocess_call):
    from core.inputs import EMS_STATS_FILES

    await run_simulation_with_dirs(tmp_path, sim_config(disable_ems=False))
    argv = captured_subprocess_call["argv"]
    assert arg_value(argv, "--DISABLE_EMS") == "false"
    for key, rel in EMS_STATS_FILES.items():
        assert arg_value(argv, f"--{key}") == str(tmp_path / "data" / rel)


async def test_log_flags_and_process_setup(tmp_path: Path, captured_subprocess_call):
    logs_dir = await run_simulation_with_dirs(tmp_path, sim_config())
    argv, kwargs = captured_subprocess_call["argv"], captured_subprocess_call["kwargs"]
    assert arg_value(argv, "--LOG_LEVEL") == constants.LOG_LEVEL
    assert arg_value(argv, "--LOGS_PATH") == str(logs_dir / "sim.log")
    assert kwargs["start_new_session"] is True
    assert kwargs["cwd"] == str(logs_dir)
    assert kwargs["stdout"].name == str(logs_dir / "stdout.log")
