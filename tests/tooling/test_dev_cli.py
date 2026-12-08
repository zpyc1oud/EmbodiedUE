"""Tests for the unified developer CLI (scripts/dev.py)."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import pytest

from scripts import dev

REPO = Path(__file__).resolve().parents[2]


def test_root_and_group_help_succeed(capsys: pytest.CaptureFixture[str]) -> None:
    assert dev.main(["--help"]) == 0
    out = capsys.readouterr().out
    for group in ("check", "test", "evidence", "build", "bench"):
        assert group in out
        assert dev.main([group, "--help"]) == 0


def test_unknown_group_and_subcommand_return_exit_2() -> None:
    assert dev.main(["nonexistent"]) == 2
    assert dev.main(["check", "nonexistent"]) == 2


def test_dispatch_passes_through_module_and_args(monkeypatch: pytest.MonkeyPatch) -> None:
    captured: list[tuple[str, list[str]]] = []

    def fake_dispatch(module_name: str, argv: list[str]) -> int:
        captured.append((module_name, argv))
        return 0

    monkeypatch.setattr(dev, "_dispatch", fake_dispatch)
    assert dev.main(["check", "boundaries", "--strict", "--json"]) == 0
    assert dev.main(["test", "e2e", "--suite", "worker"]) == 0
    assert dev.main(["check", "static", "--no-progress"]) == 0
    assert dev.main(["evidence", "render", "--summary", "summary.yaml"]) == 0
    assert dev.main(["evidence", "contact-sheet", "walk.mp4"]) == 0
    assert captured == [
        ("scripts.check_arch_boundaries", ["--strict", "--json"]),
        ("scripts.run_e2e", ["--suite", "worker"]),
        ("scripts.run_all_tests", ["--static-only", "--no-progress"]),
        ("scripts.generate_pr_evidence", ["--summary", "summary.yaml"]),
        ("scripts.make_contact_sheet", ["walk.mp4"]),
    ]


def test_dev_cli_starts_without_importing_torch() -> None:
    probe = """
import importlib.abc
import sys

class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("dev CLI attempted to import torch")

sys.meta_path.insert(0, RejectTorch())
from scripts import dev
assert dev.main(["--help"]) == 0
assert dev.main(["check", "--help"]) == 0
assert "torch" not in sys.modules
"""
    env = {**os.environ, "PYTHONPATH": os.pathsep.join((str(REPO / "src"), str(REPO)))}
    result = subprocess.run(
        [sys.executable, "-c", probe],
        cwd=REPO,
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert result.returncode == 0, result.stdout + result.stderr
