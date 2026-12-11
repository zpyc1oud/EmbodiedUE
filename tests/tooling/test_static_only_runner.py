"""Tests for scripts/run_all_tests.py --static-only preset."""

from __future__ import annotations

import re
from pathlib import Path

import pytest

from scripts import run_all_tests
from scripts.test_runner_support import TestRun

REPO = Path(__file__).resolve().parents[2]


def test_static_only_commands_mirror_ci_gates() -> None:
    stages = run_all_tests.static_only_commands("python")
    names = [name for name, _ in stages]
    assert names == [
        "Arch Boundaries",
        "Docs",
        "Policy Zoo",
        "Protocol Codegen",
        "Session State Chart",
        "Anti-Slop",
        "Ruff",
        "Ruff format",
        "Mypy",
        "Python",
    ]
    assert stages[0][1] == ["python", "scripts/check_arch_boundaries.py", "--strict"]
    assert stages[1][1] == ["python", "scripts/check_docs.py"]
    assert stages[2][1] == ["python", "scripts/validate_policy_zoo.py"]
    assert stages[3][1] == ["python", "scripts/generate_protocol.py", "--check"]
    assert stages[4][1] == ["python", "scripts/generate_state_chart.py", "--check"]
    assert stages[5][1] == ["python", "scripts/check_slop.py"]


def test_static_only_covers_every_gate_in_static_checks_workflow() -> None:
    workflow = (REPO / ".github/workflows/static-checks.yml").read_text(encoding="utf-8")
    ci_commands = re.findall(r"uv run --no-sync (.+)", workflow)
    assert ci_commands, "Expected static-checks.yml to run uv gates"

    normalized_stages = {
        tuple(arg for arg in cmd[1:] if arg != "-m") for _, cmd in run_all_tests.static_only_commands("python")
    }
    for raw_cmd in ci_commands:
        tokens = tuple(raw_cmd.strip().split())
        if tokens[0] == "python":
            tokens = tokens[1:]
        assert tokens in normalized_stages, f"CI gate missing from static_only_commands(): {raw_cmd}"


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
