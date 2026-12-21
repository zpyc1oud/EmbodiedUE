from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

from scripts import dev
from scripts.checks import check_arch_boundaries

REPO = Path(__file__).resolve().parents[2]


def test_root_and_group_help_succeed(capsys: pytest.CaptureFixture[str]) -> None:
    assert dev.main(["--help"]) == 0
    out = capsys.readouterr().out
    for group in ("check", "gen", "test", "evidence", "build", "bench", "init", "fix"):
        assert group in out
    for group in ("check", "gen", "test", "evidence", "build", "bench"):
        assert dev.main([group, "--help"]) == 0
    assert dev.main(["init", "--help"]) == 0
    assert dev.main(["fix", "--help"]) == 0


def test_unknown_group_and_subcommand_return_exit_2_with_typo_hints(
    capsys: pytest.CaptureFixture[str],
) -> None:
    assert dev.main(["nonexistent"]) == 2
    assert "Unknown dev command group" in capsys.readouterr().err

    assert dev.main(["chek"]) == 2
    assert "Did you mean 'check'?" in capsys.readouterr().err

    assert dev.main(["check", "nonexistent"]) == 2
    assert "Unknown 'check' subcommand" in capsys.readouterr().err

    assert dev.main(["check", "protocl"]) == 2
    assert "Did you mean 'protocol'?" in capsys.readouterr().err


def test_dispatch_passes_through_module_and_args(monkeypatch: pytest.MonkeyPatch) -> None:
    captured: list[tuple[str, list[str]]] = []

    def fake_dispatch(module_name: str, argv: list[str]) -> int:
        captured.append((module_name, argv))
        return 0

    monkeypatch.setattr(dev, "_dispatch", fake_dispatch)
    assert dev.main(["build", "editor", "--help"]) == 0
    assert dev.main(["check", "boundaries", "--strict", "--json"]) == 0
    assert dev.main(["check", "protocol"]) == 0
    assert dev.main(["gen", "protocol"]) == 0
    assert dev.main(["test", "e2e", "--suite", "worker"]) == 0
    assert dev.main(["test", "py", "tests/parity", "-k", "e2e"]) == 0
    assert dev.main(["test", "cooked-smoke", "--help"]) == 0
    assert dev.main(["evidence", "render", "--summary", "summary.yaml"]) == 0
    assert dev.main(["evidence", "contact-sheet", "walk.mp4"]) == 0
    assert dev.main(["init", "--no-check"]) == 0
    assert captured == [
        ("scripts.build_tools.build_editor", ["--help"]),
        ("scripts.checks.check_arch_boundaries", ["--strict", "--json"]),
        ("scripts.checks.generate_protocol", ["--check"]),
        ("scripts.checks.generate_protocol", []),
        ("scripts.testing.run_e2e", ["--suite", "worker"]),
        ("scripts.testing.run_all_tests:py_main", ["tests/parity", "-k", "e2e"]),
        ("scripts.testing.run_cooked_smoke", ["--help"]),
        ("scripts.reports.generate_pr_evidence", ["--summary", "summary.yaml"]),
        ("scripts.reports.make_contact_sheet", ["walk.mp4"]),
        ("kinegen.cli.init", ["--no-check"]),
    ]


def test_boundaries_reject_unpulled_plugin_assets_by_default(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    content = tmp_path / "engine/Plugins/UERLEngine/Content"
    content.mkdir(parents=True)
    (content / "Pointer.uasset").write_bytes(b"version https://git-lfs.github.com/spec/v1\n")

    args = ["--root", str(tmp_path), "--rule", "PLUGIN_GAME_REF", "--json"]
    assert check_arch_boundaries.main(args) == 0
    assert json.loads(capsys.readouterr().out)["ok"] is True
    assert dev.main(["check", "boundaries", *args]) == 1
    assert json.loads(capsys.readouterr().out)["ok"] is False


def test_fix_runs_format_lint_and_codegen(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    ran: list[tuple[str, list[str]]] = []

    def fake_step(label: str, cmd: list[str]) -> int:
        ran.append((label, cmd))
        return 0

    monkeypatch.setattr(dev, "_run_fix_step", fake_step)

    assert dev.main(["fix"]) == 0
    assert [label for label, _ in ran] == ["ruff format", "ruff check --fix", "protocol codegen"]

    assert ran[-1][1] == [sys.executable, "scripts/dev.py", "gen", "protocol"]

    ran.clear()
    for arg in ("--tighten", "--bogus"):
        assert dev.main(["fix", arg]) == 2
        assert f"Unknown fix argument(s): {arg}" in capsys.readouterr().err
        assert not ran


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


@pytest.mark.parametrize(
    ("args", "code", "message"),
    [
        (["check", "docs"], 0, "project Markdown files"),
        (["check", "docs", "--help"], 0, "Check project Markdown links"),
        (["check", "static", "--help"], 0, "scripts/dev.py check static"),
        (["test", "all", "--help"], 0, "scripts/dev.py test all"),
        (["test", "cooked-smoke", "--help"], 0, "--expected-model-id"),
        (["test", "e2e", "--help"], 0, "scripts/dev.py test e2e"),
        (["test", "impacted", "--help"], 0, "scripts/dev.py test impacted"),
        (["test", "py", "--help"], 0, "scripts/dev.py test py"),
        (["check", "docs", "--unknown"], 2, "--unknown"),
        (["evidence", "contact-sheet", "--help"], 0, "--cols"),
        (["evidence", "contact-sheet"], 2, "video, output"),
    ],
)
def test_dev_cli_forwards_arguments_to_leaf_parser(args: list[str], code: int, message: str) -> None:
    completed = subprocess.run(
        [sys.executable, "scripts/dev.py", *args], cwd=REPO, capture_output=True, text=True, timeout=30
    )
    assert completed.returncode == code, completed.stdout + completed.stderr
    assert message in (completed.stdout if code == 0 else completed.stderr)


@pytest.mark.parametrize(
    ("command", "options"),
    [
        ("check static", "--co"),
        ("test all", "--collectonly"),
        ("test py", "--collect-only"),
        ("test e2e", '--color=no "--collect-only"'),
        ("test impacted --json --execute --files tests/python/unit/test_cartpole_registration.py", "--collect-only"),
        ("check static", '"unterminated'),
    ],
)
def test_collection_cannot_replace_managed_pytest_execution(
    command: str, options: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    from scripts.testing.test_runner_support import TestRun

    def unexpected_run(*args: object, **kwargs: object) -> None:
        pytest.fail("invalid pytest options reached execution")

    monkeypatch.setenv("PYTEST_ADDOPTS", options)
    monkeypatch.setattr(TestRun, "__init__", unexpected_run)
    monkeypatch.setattr(subprocess, "run", unexpected_run)
    with pytest.raises(SystemExit) as error:
        dev.main(command.split())
    assert error.value.code == 2
    captured = capsys.readouterr()
    assert captured.out == ""
    assert "PYTEST_ADDOPTS" in captured.err


def test_impacted_json_stays_parseable_while_running_pytest() -> None:
    target = "tests/python/unit/test_cartpole_registration.py"
    result = subprocess.run(
        [sys.executable, "scripts/dev.py", "test", "impacted", "--files", target, "--json", "--execute"],
        cwd=REPO,
        env={**os.environ, "PYTEST_ADDOPTS": "-p no:cacheprovider"},
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout)["pytest_targets"] == [target]
    assert "passed" in result.stderr


def test_build_editor_dry_run_reads_repo_config(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    from kinegen.host import profile as host_profile_module

    ue_root = tmp_path / "UE_5.8"
    build_bat = ue_root / "Engine/Build/BatchFiles/Build.bat"
    build_bat.parent.mkdir(parents=True)
    build_bat.write_text("@echo off\n", encoding="utf-8")
    project = tmp_path / "UERLHost.uproject"
    project.write_text("{}", encoding="utf-8")
    config = tmp_path / ".kinegen.toml"
    config.write_text(f"ue_root = '{ue_root.as_posix()}'\nproject = '{project.as_posix()}'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config)

    assert dev.main(["build", "editor", "--dry-run"]) == 0
    out = capsys.readouterr().out
    assert "UERLHostEditor" in out
    assert str(build_bat.resolve()) in out
    assert str(project.resolve()) in out
