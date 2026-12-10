"""Tests for the standalone headless worker build/cook CLI helper."""

from __future__ import annotations

import importlib.util
import subprocess
import sys
from pathlib import Path
from types import ModuleType

import pytest

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "build_headless_worker.py"


def _load() -> ModuleType:
    spec = importlib.util.spec_from_file_location("build_headless_worker", SCRIPT)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_build_uat_command_avoids_cookall_and_includes_robots_cookdir(tmp_path: Path) -> None:
    module = _load()
    engine = tmp_path / "UE_5.8"
    project = tmp_path / "engine" / "UERLHost.uproject"
    output = tmp_path / ".scratch" / "cooked-host"
    robots = tmp_path / "engine" / "Content" / "Robots"

    cmd = module.build_uat_command(
        engine_root=engine,
        project=project,
        output_dir=output,
        config="Development",
        cook_dirs=[robots],
    )

    assert cmd[0] == str(engine.resolve() / "Engine" / "Build" / "BatchFiles" / "RunUAT.bat")
    assert cmd[1] == "BuildCookRun"
    assert "-cookall" not in cmd
    assert "-target=UERLHost" in cmd
    assert "-clientconfig=Development" in cmd
    assert "-build" in cmd
    assert "-cook" in cmd
    assert "-stage" in cmd
    assert "-pak" in cmd
    assert "-iostore" in cmd
    assert f"-archivedirectory={output.resolve()}" in cmd
    assert "-map=/Game/Maps/NewMap" in cmd
    additional = [arg for arg in cmd if arg.startswith("-AdditionalCookerOptions=")]
    assert len(additional) == 1
    assert f"-COOKDIR={robots.resolve().as_posix()}" in additional[0]


def test_build_uat_command_skip_build_omits_build_flag(tmp_path: Path) -> None:
    module = _load()
    cmd = module.build_uat_command(
        engine_root=tmp_path / "UE_5.8",
        project=tmp_path / "UERLHost.uproject",
        output_dir=tmp_path / "out",
        config="Test",
        cook_dirs=[tmp_path / "Robots"],
        skip_build=True,
    )

    assert "-build" not in cmd
    assert "-clientconfig=Test" in cmd


def test_resolve_staged_executable_returns_real_binary_not_wrapper(tmp_path: Path) -> None:
    module = _load()
    dev_exe = module.resolve_staged_executable(tmp_path, "Development")
    test_exe = module.resolve_staged_executable(tmp_path, "Test")

    assert dev_exe == tmp_path.resolve() / "Windows" / "UERLHost" / "Binaries" / "Win64" / "UERLHost.exe"
    assert test_exe == tmp_path.resolve() / "Windows" / "UERLHost" / "Binaries" / "Win64" / "UERLHost-Win64-Test.exe"
    with pytest.raises(ValueError, match="unsupported config"):
        module.resolve_staged_executable(tmp_path, "Shipping")


def test_cli_dry_run_prints_command_and_staged_path(tmp_path: Path) -> None:
    engine = tmp_path / "UE_5.8"
    uat = engine / "Engine" / "Build" / "BatchFiles" / "RunUAT.bat"
    uat.parent.mkdir(parents=True)
    uat.write_text("@echo should-not-run\n", encoding="utf-8")
    project = tmp_path / "UERLHost.uproject"
    project.write_text("{}\n", encoding="utf-8")
    output = tmp_path / "out"

    completed = subprocess.run(
        [
            sys.executable,
            str(SCRIPT),
            "--ue-root",
            str(engine),
            "--project",
            str(project),
            "--output-dir",
            str(output),
            "--dry-run",
        ],
        check=False,
        capture_output=True,
        text=True,
        timeout=30,
    )

    assert completed.returncode == 0
    assert "should-not-run" not in completed.stdout
    assert "BuildCookRun" in completed.stdout
    assert "-cookall" not in completed.stdout
    assert "Robots" in completed.stdout
    expected_bin = output.resolve() / "Windows" / "UERLHost" / "Binaries" / "Win64" / "UERLHost.exe"
    assert str(expected_bin) in completed.stdout
