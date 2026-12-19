from __future__ import annotations

import shlex
import sys
from collections import Counter
from collections.abc import Callable
from pathlib import Path

import pytest
import yaml

from scripts import dev
from scripts.testing import run_all_tests
from scripts.testing.test_runner_support import TestRun

REPO = Path(__file__).resolve().parents[2]


def test_static_only_commands_mirror_ci_gates() -> None:
    commands = [tuple(cmd) for _, cmd in run_all_tests.static_only_commands("python")]
    assert Counter(commands) == Counter(
        [
            ("python", "scripts/dev.py", "check", "boundaries"),
            ("python", "scripts/dev.py", "check", "docs"),
            ("python", "scripts/dev.py", "check", "protocol"),
            ("python", "-m", "ruff", "check"),
            ("python", "-m", "ruff", "format", "--check"),
            ("python", "-m", "mypy"),
            ("python", "-m", "pytest", "-q", "--strict-markers", "--strict-config", "-o", "addopts="),
        ]
    )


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
        return 7 if index == 1 else 0

    monkeypatch.setattr(TestRun, "run", fake_run)
    rc = dev.main(["check", "static", "--no-progress", "--output-dir", str(tmp_path / "run")])
    assert rc == 7
    assert [idx for idx, _ in executed] == [0, 1]


def test_static_only_defaults_to_parallel_python_shards_and_supports_serial_override(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    serial_runs: list[int] = []
    parallel_runs: list[tuple[int, int]] = []

    def fake_run(self: TestRun, index: int, command: list[str], **_kwargs: object) -> int:
        del self, command
        serial_runs.append(index)
        return 0

    def fake_parallel(
        self: TestRun,
        tasks: list[tuple[int, list[str]]],
        *,
        max_workers: int,
        stagger_s: float = 0.0,
    ) -> int:
        del self, stagger_s
        parallel_runs.append((len(tasks), max_workers))
        return 0

    monkeypatch.setattr(TestRun, "run", fake_run)
    monkeypatch.setattr(TestRun, "run_parallel", fake_parallel)

    expected_shards = len(run_all_tests.discover_python_shards(run_all_tests._default_python_jobs()))
    assert dev.main(["check", "static", "--no-progress", "--output-dir", str(tmp_path / "parallel")]) == 0
    assert serial_runs == [0, 1, 2, 3, 4, 5]
    assert parallel_runs == [(expected_shards, expected_shards)]

    serial_runs.clear()
    parallel_runs.clear()
    assert (
        dev.main(["check", "static", "--python-jobs", "1", "--no-progress", "--output-dir", str(tmp_path / "serial")])
        == 0
    )
    assert serial_runs == [0, 1, 2, 3, 4, 5, 6]
    assert parallel_runs == []


@pytest.mark.parametrize(
    ("command", "hint"),
    [
        ("check static --ue-automation-only", "test all --ue-automation-only"),
        ("check static --project host.uproject", "--project"),
        ("check static --fast", "--fast"),
        ("test all --static-only", "check static"),
        ("test all --static-only --ue-automation-only", "check static"),
        ("test all --ue-automation-only --fast", "--fast"),
        ("test all --python-jobs 1 --ue-automation-only", "--python-jobs"),
        ("test all --ue-automation-only --e2e-jobs 2", "--e2e-jobs"),
    ],
)
def test_mismatched_scope_is_rejected_before_creating_a_run(
    command: str, hint: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    def unexpected_run(*args: object, **kwargs: object) -> None:
        pytest.fail("invalid scope created a test run")

    monkeypatch.setattr(TestRun, "__init__", unexpected_run)
    with pytest.raises(SystemExit) as error:
        dev.main(command.split())
    assert error.value.code == 2
    assert hint in capsys.readouterr().err


@pytest.mark.parametrize(
    ("entry", "flag", "hint"),
    [
        (run_all_tests.static_main, "--ue-automation-only", "test all --ue-automation-only"),
        (run_all_tests.main, "--static-only", "check static"),
    ],
)
def test_direct_entrypoint_hints_when_argv_is_none(
    entry: Callable[[list[str] | None], int],
    flag: str,
    hint: str,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.setattr(sys, "argv", ["run_all_tests", flag])
    with pytest.raises(SystemExit) as error:
        entry(None)
    assert error.value.code == 2
    assert hint in capsys.readouterr().err
