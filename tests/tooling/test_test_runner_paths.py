"""The test runners use product host profiles and explicit path precedence."""

from __future__ import annotations

import argparse
import runpy
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path
from typing import NoReturn, cast

import pytest
import yaml

from scripts.testing.test_runner_support import TestRun, add_runner_flags
from tests.e2e.support.host import host_environment, resolve_test_host, worker_log_path
from uerl.errors import ConfigError


@pytest.fixture(autouse=True)
def clean_host_environment(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    for variable in ("UE_ROOT", "UE_58_ROOT", "UERL_HOST_PROFILE", "UERL_TEST_UE_EXECUTABLE", "UERL_TEST_PROJECT"):
        monkeypatch.delenv(variable, raising=False)
    monkeypatch.setattr(Path, "home", lambda: tmp_path)


def profile_file(tmp_path: Path) -> Path:
    profile = tmp_path / "host.toml"
    profile.write_text('ue_executable = "Custom Engine/editor.exe"\nproject = "Custom Project/host.uproject"\n')
    return profile


@pytest.mark.parametrize("variable", ["UE_ROOT", "UE_58_ROOT"])
def test_worker_runner_uses_custom_engine_root(variable: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv(variable, str(tmp_path / "Custom Engine"))
    script = Path(__file__).resolve().parents[1] / "e2e/support/worker_runner.py"
    settings = runpy.run_path(str(script))
    assert Path(settings["UE_CMD"]) == tmp_path / "Custom Engine/Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
    assert Path(settings["UPROJECT"]).is_file()


def test_profile_beats_root_fallback_and_resolves_relative_paths(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    monkeypatch.setenv("UERL_HOST_PROFILE", str(profile_file(tmp_path)))
    monkeypatch.setenv("UE_ROOT", str(tmp_path / "ignored"))
    host = resolve_test_host()
    assert host.ue_executable == tmp_path / "Custom Engine/editor.exe"
    assert host.project == tmp_path / "Custom Project/host.uproject"
    assert host.sources == {"ue_executable": "profile", "project": "profile"}


def test_explicit_paths_beat_profile_and_pass_to_child(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    host = resolve_test_host(
        profile_path=profile_file(tmp_path),
        ue_executable=tmp_path / "selected.exe",
        project=tmp_path / "selected.uproject",
    )
    for key, value in host_environment(host, tmp_path / "reports").items():
        monkeypatch.setenv(key, value)
    child = resolve_test_host()
    assert child.ue_executable == tmp_path / "selected.exe"
    assert child.project == tmp_path / "selected.uproject"
    assert child.profile_path == tmp_path / "host.toml"


def test_absent_default_profile_stays_optional_in_child(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    host = resolve_test_host()
    environment = host_environment(host, tmp_path)
    assert "UERL_HOST_PROFILE" not in environment
    for key, value in environment.items():
        monkeypatch.setenv(key, value)
    assert resolve_test_host().project == host.project.resolve()


def test_explicit_missing_profile_is_not_ignored(tmp_path: Path) -> None:
    with pytest.raises(ConfigError, match="Cannot read host profile"):
        resolve_test_host(profile_path=tmp_path / "missing.toml")


def test_root_precedence(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("UE_ROOT", str(tmp_path / "first"))
    monkeypatch.setenv("UE_58_ROOT", str(tmp_path / "second"))
    assert resolve_test_host().ue_executable == tmp_path / "first/Engine/Binaries/Win64/UnrealEditor-Cmd.exe"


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
    # In the Git directory HEAD resolves, but status needs a working tree.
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
    parser = argparse.ArgumentParser()
    add_runner_flags(parser)
    args = parser.parse_args(["--ue-executable", str(tmp_path / "missing.exe")])
    run = TestRun(tmp_path / "reports", ["UE", "later"], 2)
    assert not run.configure_host(args, 0)
    assert [stage.status for stage in run.stages] == ["blocked", "not_run"]
    assert "missing.exe" in str(run.stages[0].detail)
    assert run.stages[0].command is None


def test_worker_logs_are_unique_in_selected_output_directory(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("UERL_TEST_OUTPUT_DIR", str(tmp_path))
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
    from tests.e2e.support import worker_runner
    from uerl import ResolvedRunConfig, UERLSession

    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.setattr(worker_runner, "UE_CMD", str(executable))
    monkeypatch.setattr(worker_runner, "UPROJECT", str(project))
    settings = runpy.run_path(str(Path(worker_runner.__file__).parents[1] / (module + ".py")))

    def capture(config: ResolvedRunConfig, **kwargs: object) -> NoReturn:
        assert config.session.worker_executable == executable
        assert Path(config.session.worker_args[0]) == project
        raise _LaunchBoundaryReached

    monkeypatch.setattr(UERLSession, "open", capture)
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
        ("test_phantomx_walk_export", "test_phantomx_walk_export_produces_valid_uerlpol"),
    ],
)
def test_e2e_training_child_uses_selected_host(
    module: str, case: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from tests.e2e.support import worker_runner

    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    monkeypatch.setattr(worker_runner, "UE_CMD", str(executable))
    monkeypatch.setattr(worker_runner, "UPROJECT", str(project))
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
