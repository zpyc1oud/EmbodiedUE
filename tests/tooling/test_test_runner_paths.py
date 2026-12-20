from __future__ import annotations

import argparse
import json
import os
import runpy
import shutil
import subprocess
import sys
import tomllib
from collections.abc import Callable
from pathlib import Path
from typing import NoReturn, cast

import pytest
import yaml

from kinegen.errors import ConfigError
from kinegen.host import profile as host_profile_module
from scripts.testing.test_runner_support import TestRun, add_runner_flags
from tests.e2e.support.host import host_environment, resolve_test_host, worker_log_path


@pytest.fixture(autouse=True)
def clean_host_environment(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", tmp_path / ".kinegen.toml")
    for name in ("KINEGEN_TEST_UE_ROOT", "KINEGEN_TEST_UE_EXECUTABLE", "KINEGEN_TEST_PROJECT"):
        monkeypatch.delenv(name, raising=False)


def config_file(tmp_path: Path) -> Path:
    config = tmp_path / ".kinegen.toml"
    config.write_text('ue_root = "Custom Engine"\nproject = "Custom Project/host.uproject"\n', encoding="utf-8")
    return config


def test_worker_runner_reads_repo_config_lazily(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    from tests.e2e.support import worker_runner

    config_file(tmp_path)
    assert (
        Path(worker_runner.ue_cmd())
        == (tmp_path / "Custom Engine/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    )
    assert Path(worker_runner.uproject()) == (tmp_path / "Custom Project/host.uproject").resolve()


def test_explicit_paths_beat_config_and_output_env_passes_to_child(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    config = config_file(tmp_path)
    host = resolve_test_host(
        config_path=config,
        ue_executable=tmp_path / "selected.exe",
        project=tmp_path / "selected.uproject",
    )
    assert host.ue_executable == (tmp_path / "selected.exe").resolve()
    assert host.project == (tmp_path / "selected.uproject").resolve()
    environment = host_environment(host, tmp_path / "reports")
    assert environment["KINEGEN_TEST_OUTPUT_DIR"] == str(tmp_path / "reports")
    child = resolve_test_host()
    assert child.config_path == config.resolve()
    assert child.ue_executable == (tmp_path / "Custom Engine/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()


@pytest.mark.parametrize("stale_config", [False, True])
def test_runner_passes_the_selected_host_to_a_real_e2e_subprocess(
    stale_config: bool, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    config = config_file(tmp_path) if stale_config else tmp_path / ".kinegen.toml"
    root = tmp_path / "Selected Engine"
    exe = root / "Engine/Binaries/Win64/Custom Cmd.exe"
    project = tmp_path / "Selected project.uproject"
    exe.parent.mkdir(parents=True)
    exe.touch()
    project.touch()
    monkeypatch.setenv("KINEGEN_TEST_UE_ROOT", "stale root")
    monkeypatch.setenv("KINEGEN_TEST_UE_EXECUTABLE", "stale executable")
    monkeypatch.setenv("KINEGEN_TEST_PROJECT", "stale project")
    parser = argparse.ArgumentParser()
    add_runner_flags(parser)
    args = parser.parse_args(["--ue-root", str(root), "--ue-executable", str(exe), "--project", str(project)])
    run = TestRun(tmp_path / "reports", ["host"], 30, show_progress=False)
    assert run.configure_host(args, 0)
    assert run.host is not None
    assert run.host.config_path == config
    assert (
        run.run(
            0,
            [
                sys.executable,
                "-c",
                "from tests.e2e.support.host import resolve_test_host; "
                "from tests.e2e.support.worker_runner import ue_cmd, uproject; "
                "import json; print(json.dumps([str(resolve_test_host().ue_root), ue_cmd(), uproject()]))",
            ],
        )
        == 0
    )
    summary = yaml.safe_load((run.directory / "summary.yaml").read_text(encoding="utf-8"))
    selected = [str(path.resolve()) for path in (root, exe, project)]
    assert [summary["host"][key] for key in ("ue_root", "ue_executable", "project")] == selected
    stdout = (run.directory / "01.stdout.log").read_text(encoding="utf-8")
    assert json.loads(stdout.strip()) == selected


@pytest.mark.parametrize(("workflow", "job"), [("checks", "ue-windows"), ("release", "ue-windows-release")])
@pytest.mark.parametrize("stale_config", [False, True])
def test_windows_workflow_initializes_checkout_host_before_build(
    workflow: str, job: str, stale_config: bool, tmp_path: Path
) -> None:
    repo = Path(__file__).resolve().parents[2]
    yml_path = repo / ".github" / "workflows" / f"ue-windows-{workflow}.yml"
    steps = yaml.safe_load(yml_path.read_text(encoding="utf-8"))["jobs"][job]["steps"]
    names = [step["name"] for step in steps]
    init_index = names.index("Initialize UE host profile")
    assert init_index < names.index("Build UERLHostEditor")
    assert steps[init_index]["shell"] == "pwsh"
    pwsh = shutil.which("pwsh")
    if pwsh is None or shutil.which("uv") is None:
        pytest.skip("PowerShell and uv are required to execute the workflow step")
    work = tmp_path / "Checkout with spaces"
    scripts = work / "scripts"
    scripts.mkdir(parents=True)
    shutil.copy2(repo / "scripts/dev.py", scripts)
    shutil.copytree(repo / "src/kinegen", work / "src/kinegen", ignore=shutil.ignore_patterns("__pycache__"))
    project = work / "engine/UERLHost.uproject"
    project.parent.mkdir()
    project.write_text("{}", encoding="utf-8")
    root = tmp_path / "Engine with spaces & brackets [5.8]"
    for part in ("Engine/Binaries/Win64/UnrealEditor-Cmd.exe", "Engine/Build/BatchFiles/Build.bat"):
        path = root / part
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    config = work / ".kinegen.toml"
    if stale_config:
        config.write_text('ue_root = "old engine"\nproject = "old project"\n', encoding="utf-8")
    proc = subprocess.run(
        [pwsh, "-NoProfile", "-NonInteractive", "-Command", steps[init_index]["run"]],
        cwd=work,
        env={**os.environ, "UE_ROOT": str(root.resolve()), "UV_PYTHON": sys.executable},
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert tomllib.loads(config.read_text(encoding="utf-8")) == {
        "ue_root": root.resolve().as_posix(),
        "project": project.resolve().as_posix(),
    }


def test_missing_config_raises_clear_error(tmp_path: Path) -> None:
    with pytest.raises(ConfigError) as error:
        resolve_test_host(config_path=tmp_path / "missing.toml")
    assert error.value.code == "HOST_CONFIG_MISSING"


@pytest.mark.parametrize("case", ["no_commit", "status_unavailable", "detached", "dirty"])
def test_saved_run_preserves_git_uncertainty_and_detached_head(
    case: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    for key in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_OBJECT_DIRECTORY"):
        monkeypatch.delenv(key, raising=False)
    repo = tmp_path / "git"
    repo.mkdir()

    def git(*args: str) -> str:
        return subprocess.check_output(["git", *args], cwd=repo, text=True).strip()

    git("init", "-q")
    commit = "unavailable"
    if case != "no_commit":
        git(
            "-c",
            "user.name=Fixture",
            "-c",
            "user.email=test@example.invalid",
            "-c",
            "commit.gpgSign=false",
            "commit",
            "-q",
            "--allow-empty",
            "-m",
            "fixture",
        )
        git("switch", "--detach", "-q")
        commit = git("rev-parse", "HEAD")
    if case == "dirty":
        (repo / "change.txt").write_text("change", encoding="utf-8")
        git("add", "-f", "change.txt")
    root = repo / ".git" if case == "status_unavailable" else repo
    monkeypatch.setattr("scripts.testing.test_runner_support.REPO_ROOT", root)
    run = TestRun(tmp_path / "reports", ["Probe"], 15, show_progress=False)
    assert run.run(0, [sys.executable, "-c", "print('ok')"]) == 0
    path = run.directory / "summary.yaml"
    provenance = yaml.safe_load(path.read_text(encoding="utf-8"))["git"]
    assert provenance["commit"] == commit
    assert provenance["dirty"] is {"detached": False, "dirty": True}.get(case)
    assert provenance["dirty_files"] == (["change.txt"] if case == "dirty" else [])
    if case == "detached":
        assert provenance["branch"] == "HEAD"
    proc = subprocess.run(
        [sys.executable, "scripts/dev.py", "evidence", "render", "--summary", str(path), "--strict"],
        cwd=Path(__file__).resolve().parents[2],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    assert proc.returncode == (0 if case == "detached" else 1), proc.stderr
    assert ("**Overall**: **Passed**" in proc.stdout) == (case == "detached")
    if case in {"no_commit", "status_unavailable"}:
        assert "Working Tree: **Unknown**" in proc.stdout


def test_missing_host_is_blocked_without_running_stage(tmp_path: Path) -> None:
    config_file(tmp_path)
    parser = argparse.ArgumentParser()
    add_runner_flags(parser)
    args = parser.parse_args(["--ue-executable", str(tmp_path / "missing.exe")])
    run = TestRun(tmp_path / "reports", ["UE", "later"], 2)
    assert not run.configure_host(args, 0)
    assert [stage.status for stage in run.stages] == ["blocked", "not_run"]
    assert "missing.exe" in str(run.stages[0].detail)
    assert run.stages[0].command is None


def test_worker_logs_are_unique_in_selected_output_directory(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("KINEGEN_TEST_OUTPUT_DIR", str(tmp_path))
    first = Path(worker_log_path("worker"))
    first.write_text("previous evidence")
    second = Path(worker_log_path("worker"))
    assert first != second
    assert first.parent == second.parent == tmp_path
    assert first.read_text() == "previous evidence"


class _LaunchBoundaryReached(Exception):
    pass


@pytest.mark.parametrize(
    ("module", "case"),
    [
        ("test_phantomx_worker", "test_phantomx_contact_force_fields_round_trip_as_nonnegative_finite_values"),
        ("test_phantomx_worker", "test_phantomx_default_pose_settles_without_spurious_reset"),
        ("test_event_manager", "test_startup_terrain_level_event_reaches_session"),
        ("test_terrain_curriculum", "test_real_ue_negotiates_all_terrain_tiers_and_resets_each_slot"),
    ],
)
def test_e2e_session_launch_uses_selected_host(
    module: str,
    case: str,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from kinegen import KineGenSession, ResolvedRunConfig
    from tests.e2e.support import worker_runner

    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.setattr(worker_runner, "ue_cmd", lambda: str(executable))
    monkeypatch.setattr(worker_runner, "uproject", lambda: str(project))
    settings = runpy.run_path(str(Path(worker_runner.__file__).parents[1] / (module + ".py")))

    def capture(config: ResolvedRunConfig, **kwargs: object) -> NoReturn:
        assert config.session.worker_executable == executable
        assert Path(config.session.worker_args[0]) == project
        raise _LaunchBoundaryReached

    monkeypatch.setattr(KineGenSession, "open", capture)
    callback = cast(Callable[..., None], settings[case])

    def _invoke() -> None:
        if case == "test_phantomx_default_pose_settles_without_spurious_reset":
            callback(tmp_path, terrain_level=0, shared_ue_host=None)
        elif case == "test_phantomx_contact_force_fields_round_trip_as_nonnegative_finite_values":
            callback(
                tmp_path,
                map_name="/Engine/Maps/Entry",
                shared_ue_host=None,
            )
        else:
            callback(tmp_path, shared_ue_host=None)

    with pytest.raises(_LaunchBoundaryReached):
        _invoke()


@pytest.mark.parametrize(
    ("module", "case"),
    [
        ("test_phantomx_worker", "test_generic_phantomx_training_retains_position_targets"),
        ("test_phantomx_walk_export", "test_phantomx_walk_export_produces_valid_onnx"),
    ],
)
def test_e2e_training_child_uses_selected_host(
    module: str, case: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from tests.e2e.support import worker_runner

    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    monkeypatch.setattr(worker_runner, "ue_cmd", lambda: str(executable))
    monkeypatch.setattr(worker_runner, "uproject", lambda: str(project))
    settings = runpy.run_path(str(Path(worker_runner.__file__).parents[1] / (module + ".py")))

    def capture(command: list[str], **kwargs: object) -> NoReturn:
        assert command[command.index("--ue-executable") + 1] == str(executable)
        assert command[command.index("--project") + 1] == str(project)
        raise _LaunchBoundaryReached

    for callback in settings.values():
        if callable(callback) and getattr(callback, "__module__", None) == "<run_path>":
            monkeypatch.setitem(callback.__globals__, "run_owned_command", capture)
    with pytest.raises(_LaunchBoundaryReached):
        cast(Callable[..., None], settings[case])(tmp_path)
