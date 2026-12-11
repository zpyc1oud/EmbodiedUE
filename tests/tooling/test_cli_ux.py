"""UX and discoverability tests for the user-facing ``uerl`` CLI."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import pytest

from uerl.cli import main as cli_main
from uerl.cli import play as cli_play
from uerl.cli import train as cli_train

REPO = Path(__file__).resolve().parents[2]


def test_root_help_groups_commands_with_descriptions(capsys: pytest.CaptureFixture[str]) -> None:
    assert cli_main.main(["--help"]) == 0
    out = capsys.readouterr().out
    assert "Core workflow:" in out
    assert "Inspect & troubleshoot:" in out
    for command in cli_main._COMMANDS:
        assert command in out
    assert "--version" in out


def test_version_flag_prints_version(capsys: pytest.CaptureFixture[str]) -> None:
    assert cli_main.main(["--version"]) == 0
    out = capsys.readouterr().out.strip()
    assert out.startswith("uerl ")

    assert cli_main.main(["-V"]) == 0
    assert capsys.readouterr().out.strip() == out


def test_unknown_command_suggests_close_match(capsys: pytest.CaptureFixture[str]) -> None:
    with pytest.raises(SystemExit) as exc:
        cli_main.main(["trani"])
    assert exc.value.code == 2
    err = capsys.readouterr().err
    assert "unknown command 'trani'" in err
    assert "Did you mean 'train'?" in err

    with pytest.raises(SystemExit) as exc2:
        cli_main.main(["totally-unknown-cmd"])
    assert exc2.value.code == 2
    err = capsys.readouterr().err
    assert "Did you mean" not in err


def test_train_and_play_help_expose_grouped_options_and_examples() -> None:
    train_help = cli_train._parser().format_help()
    for heading in ("Training:", "Run & continuation:", "UE host & display:", "Debugging:", "Examples:"):
        assert heading in train_help

    play_help = cli_play._parser().format_help()
    for heading in ("Target & evaluation:", "UE host & display:", "Controller & recording:", "Examples:"):
        assert heading in play_help


def test_cli_help_and_version_do_not_import_torch() -> None:
    probe = """
import importlib.abc
import sys

class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("uerl CLI attempted to import torch")

sys.meta_path.insert(0, RejectTorch())
from uerl.cli import main as cli_main
assert cli_main.main(["--help"]) == 0
assert cli_main.main(["--version"]) == 0
assert "torch" not in sys.modules
"""
    env = {**os.environ, "PYTHONPATH": str(REPO / "src")}
    result = subprocess.run(
        [sys.executable, "-c", probe],
        cwd=REPO,
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert result.returncode == 0, result.stdout + result.stderr
