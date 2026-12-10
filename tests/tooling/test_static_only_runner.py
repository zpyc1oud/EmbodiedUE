"""Tests for scripts/run_all_tests.py --static-only preset."""

from __future__ import annotations

from pathlib import Path

import pytest

from scripts import run_all_tests
from scripts.test_runner_support import TestRun


def test_static_only_commands_mirror_ci_gates() -> None:
    stages = run_all_tests.static_only_commands("python")
    names = [name for name, _ in stages]
    assert names == ["Arch Boundaries", "Docs", "Ruff", "Ruff format", "Mypy", "Python"]
    assert stages[0][1] == ["python", "scripts/check_arch_boundaries.py", "--strict"]
    assert stages[1][1] == ["python", "scripts/check_docs.py"]


def test_static_only_executes_stages_and_stops_on_first_failure(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    executed: list[tuple[int, list[str]]] = []

    def fake_run(self: TestRun, index: int, command: list[str], **_kwargs: object) -> int:
        del self
        executed.append((index, command))
        return 1 if index == 1 else 0

    monkeypatch.setattr(TestRun, "run", fake_run)
    rc = run_all_tests.main(["--static-only", "--no-progress", "--output-dir", str(tmp_path / "run")])
    assert rc == 1
    assert [idx for idx, _ in executed] == [0, 1]
