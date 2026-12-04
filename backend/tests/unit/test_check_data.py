"""python -m core.check_data: exit code and messages on real folder layouts."""

from __future__ import annotations

import core.check_data as check_data
import core.config as config
from core.inputs import ALWAYS_REQUIRED
from tests.real_data import make_stub_data_dir


def _run(monkeypatch, capsys, data_dir) -> tuple[int, str]:
    monkeypatch.setattr(config, "DATA_DIR", data_dir)
    code = check_data.main()
    return code, capsys.readouterr().out


def test_empty_data_dir_fails_listing_every_required_file(monkeypatch, capsys, tmp_path):
    code, out = _run(monkeypatch, capsys, tmp_path)
    assert code == 1
    for name in ALWAYS_REQUIRED:
        assert f"missing (always required): {tmp_path / name}" in out


def test_complete_data_dir_passes_and_notes_optional_files(monkeypatch, capsys, tmp_path):
    code, out = _run(monkeypatch, capsys, make_stub_data_dir(tmp_path))
    assert code == 0
    assert "ERROR" not in out
    assert f"missing (needed for FIREBEATS dispatch policy): {tmp_path / 'beats.bin'}" in out
    assert f"missing (UI map only): {tmp_path / 'stations.csv'}" in out


def test_crlf_csv_fails_naming_file_and_line(monkeypatch, capsys, tmp_path):
    data_dir = make_stub_data_dir(tmp_path)
    plan = data_dir / "ResponsePlan.csv"
    plan.write_bytes(plan.read_bytes().replace(b"\n", b"\r\n"))
    code, out = _run(monkeypatch, capsys, data_dir)
    assert code == 1
    assert f"{plan}: line 1 ends with CRLF" in out


def test_first_crlf_line_counts_lines(tmp_path):
    path = tmp_path / "x.csv"
    path.write_bytes(b"a\nb\nc\r\nd\n")
    assert check_data.first_crlf_line(path) == 3
    path.write_bytes(b"a\nb\n")
    assert check_data.first_crlf_line(path) is None
