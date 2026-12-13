"""Tests for scripts/run_all_tests.py --static-only preset."""

from __future__ import annotations

import shlex
from collections import Counter
from pathlib import Path

import pytest
import yaml

from scripts import run_all_tests
from scripts.test_runner_support import TestRun

REPO = Path(__file__).resolve().parents[2]


def test_static_only_commands_mirror_ci_gates() -> None:
    gates: dict[str, list[str]] = {}
    for _, (python, *args) in run_all_tests.static_only_commands("python"):
        assert python == "python"
        if args[0] == "-m":
            args = args[1:]
        else:
            assert args[0].endswith(".py")
        tool = args.pop(0)
        if tool == "ruff":
            tool = f"ruff {args.pop(0)}"
        assert tool not in gates, f"duplicate gate: {tool}"
        gates[tool] = args

    assert gates.keys() == {
        "scripts/check_arch_boundaries.py",
        "scripts/check_docs.py",
        "scripts/generate_protocol.py",
        "scripts/check_slop.py",
        "ruff check",
        "ruff format",
        "mypy",
        "pytest",
    }
    assert "--strict" in gates["scripts/check_arch_boundaries.py"]
    assert "--check" in gates["scripts/generate_protocol.py"]
    assert "--check" in gates["ruff format"]
    assert gates["pytest"] == ["-q", "--strict-markers", "--strict-config", "-o", "addopts="]


def test_static_only_covers_every_gate_in_static_checks_workflow() -> None:
    workflow = yaml.safe_load((REPO / ".github/workflows/static-checks.yml").read_text(encoding="utf-8"))
    ci_commands = []
    for step in workflow["jobs"]["static-checks"]["steps"]:
        tokens = shlex.split(step.get("run", ""), comments=True)
        if tokens[:3] == ["uv", "run", "--no-sync"]:
            command = tokens[3:]
            if command[0] != "python":
                command = ["python", "-m", *command]
            ci_commands.append(tuple(command))

    local_commands = [tuple(cmd) for _, cmd in run_all_tests.static_only_commands("python")]
    assert Counter(ci_commands) == Counter(local_commands)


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
