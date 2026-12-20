from __future__ import annotations

from pathlib import Path
from typing import NoReturn

import pytest
import torch

from kinegen.cli import play, train
from kinegen.core.config import ResolvedRunConfig
from kinegen.host import profile as host_profile_module
from kinegen.runtime.session import KineGenSession
from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
from tests.python.run_config_files import write_resolved_config

COMMANDS = {"train": train.main, "play": play.main}


def _write_checkpoint(path: Path) -> None:
    torch.save({"infos": {}}, path)


class SessionBoundaryReached(Exception):
    pass


def command_args(command: str, root: Path) -> list[str]:
    checkpoint = root / "model.pt"
    _write_checkpoint(checkpoint)
    args = ["--task", CARTPOLE_TASK_ID, "--device", "cpu", "--session.port", "44555"]
    if command == "train":
        return args + ["--run-dir", str(root / "output"), "--num-envs", "1"]
    from kinegen.core.config.canonical import to_jsonable
    from kinegen.training import build_run_config

    payload = to_jsonable(build_run_config(CARTPOLE_TASK_ID))
    payload["worker"]["decimation"] = [3, 3]
    payload["task"]["rew_scale_alive"] = 0.75
    payload["runner"]["parameters"]["hidden_dims"] = [64, 64]
    write_resolved_config(root, payload)
    args += ["--checkpoint", str(checkpoint)]
    return args


def capture_session(monkeypatch: pytest.MonkeyPatch) -> list[ResolvedRunConfig]:
    captured: list[ResolvedRunConfig] = []

    def capture(config: ResolvedRunConfig, **kwargs: object) -> NoReturn:
        captured.append(config)
        raise SessionBoundaryReached

    monkeypatch.setattr(KineGenSession, "open", capture)
    return captured


@pytest.mark.parametrize("command", COMMANDS)
def test_runtime_commands_use_repo_config(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
) -> None:
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'UE'\nproject = 'host/project.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    captured = capture_session(monkeypatch)
    with pytest.raises(SessionBoundaryReached):
        COMMANDS[command](command_args(command, tmp_path))
    (config,) = captured
    assert config.session.worker_executable == (tmp_path / "UE/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    assert config.session.worker_args[0] == str((tmp_path / "host/project.uproject").resolve())
    assert "-uerlport=44555" in config.session.worker_args


@pytest.mark.parametrize("command", COMMANDS)
@pytest.mark.parametrize("explicit_paths", ["none", "ue_root", "executable", "project", "both"])
def test_config_and_flag_precedence_reaches_session(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
    explicit_paths: str,
) -> None:
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'configured_ue'\nproject = 'configured.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    args = command_args(command, tmp_path)
    expected_executable = (tmp_path / "configured_ue/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    expected_project = (tmp_path / "configured.uproject").resolve()
    if explicit_paths == "ue_root":
        expected_executable = (tmp_path / "flag_ue/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
        args += ["--ue-root", str(tmp_path / "flag_ue")]
    elif explicit_paths in ("executable", "both"):
        expected_executable = Path("flag.exe").resolve()
        args += ["--ue-executable", "flag.exe"]
    if explicit_paths in ("project", "both"):
        expected_project = Path("flag.uproject").resolve()
        args += ["--project", "flag.uproject"]
    captured = capture_session(monkeypatch)
    with pytest.raises(SessionBoundaryReached):
        COMMANDS[command](args)
    (config,) = captured
    assert config.session.worker_executable == expected_executable
    assert config.session.worker_args[0] == str(expected_project)
    assert config.session.worker_args[1] == "/Engine/Maps/Entry"
    assert config.session.port == 44555


@pytest.mark.parametrize("command", COMMANDS)
def test_dotted_launch_overrides_still_win_over_config_and_flags(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
) -> None:
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'profile_ue'\nproject = 'profile.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    captured = capture_session(monkeypatch)
    args = command_args(command, tmp_path) + [
        "--ue-root",
        str(tmp_path / "ignored_ue"),
        "--ue-executable",
        "flag.exe",
        "--project",
        "flag.uproject",
        "--session.worker_executable",
        "dotted.exe",
        "--session.worker_args",
        "['dotted.uproject', '-custom']",
    ]
    with pytest.raises(SessionBoundaryReached):
        COMMANDS[command](args)
    (config,) = captured
    assert config.session.worker_executable == Path("dotted.exe")
    assert config.session.worker_args == ("dotted.uproject", "-custom")


@pytest.mark.parametrize("command", COMMANDS)
@pytest.mark.parametrize("bad_config", ["missing", "malformed"])
def test_attach_ignores_host_config_and_never_launches_a_worker(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
    bad_config: str,
) -> None:
    from kinegen.core.config import LaunchMode, SessionConfig
    from kinegen.runtime.session import WorkerOwnership, WorkerProcessController

    config_file = tmp_path / ".kinegen.toml"
    if bad_config == "malformed":
        config_file.write_text("invalid = [", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    real_open = KineGenSession.open
    captured: list[ResolvedRunConfig] = []

    def forbidden_process(*args: object, **kwargs: object) -> NoReturn:
        pytest.fail("attach must not start a Worker process")

    controller = WorkerProcessController(popen_factory=forbidden_process)

    def stop_before_connect(config: SessionConfig) -> NoReturn:
        assert config.mode is LaunchMode.ATTACH
        assert controller.handle is not None
        assert controller.handle.ownership is WorkerOwnership.ATTACHED
        assert controller.handle.process is None
        raise SessionBoundaryReached

    def open_at_bridge(config: ResolvedRunConfig, **kwargs: object) -> KineGenSession:
        captured.append(config)
        return real_open(config, process_controller=controller, bridge_factory=stop_before_connect)

    monkeypatch.setattr(KineGenSession, "open", open_at_bridge)
    args = command_args(command, tmp_path) + [
        "--session.mode",
        "attach",
        "--ue-root",
        "ignored_ue",
        "--ue-executable",
        "ignored.exe",
        "--project",
        "ignored.uproject",
    ]
    with pytest.raises(SessionBoundaryReached):
        COMMANDS[command](args)
    (config,) = captured
    assert config.session.worker_executable is None
    assert config.session.worker_args == ()
    assert config.session.port == 44555


@pytest.mark.parametrize("command", COMMANDS)
def test_missing_host_config_fails_before_session(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", tmp_path / "missing.toml")
    captured = capture_session(monkeypatch)
    assert COMMANDS[command](command_args(command, tmp_path)) == 1
    assert captured == []
    assert "not found" in capsys.readouterr().out


@pytest.mark.parametrize("command", ["play"])
def test_machine_paths_do_not_replace_saved_task_semantics(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
) -> None:

    from kinegen.core.config.canonical import to_jsonable
    from kinegen.training import build_run_config

    source = tmp_path / "saved-run"
    source.mkdir()
    _write_checkpoint(source / "model_final.pt")
    payload = to_jsonable(build_run_config(CARTPOLE_TASK_ID))
    payload["worker"]["decimation"] = [3, 3]
    payload["task"]["rew_scale_alive"] = 0.75
    payload["runner"]["parameters"]["hidden_dims"] = [64, 64]
    payload["session"]["worker_executable"] = "old-machine.exe"
    payload["session"]["worker_args"] = ["old-machine.uproject"]
    snapshot = write_resolved_config(source, payload)
    before = snapshot.read_bytes()
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'new_ue'\nproject = 'new-machine.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    captured = capture_session(monkeypatch)
    with pytest.raises(SessionBoundaryReached):
        COMMANDS[command](["--task", CARTPOLE_TASK_ID, "--run", str(source), "--device", "cpu"])
    (config,) = captured
    assert (
        config.session.worker_executable == (tmp_path / "new_ue/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    )
    assert config.session.worker_args[0] == str((tmp_path / "new-machine.uproject").resolve())
    assert config.worker.decimation == (3, 3)
    assert to_jsonable(config.task)["rew_scale_alive"] == 0.75
    assert config.runner.parameters["hidden_dims"] == (64, 64)
    assert snapshot.read_bytes() == before


@pytest.mark.parametrize("command", COMMANDS)
def test_changing_host_config_changes_only_session_settings(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    command: str,
) -> None:
    from kinegen.core.config.canonical import to_jsonable

    captured = capture_session(monkeypatch)
    for machine in ("first", "second"):
        config_file = tmp_path / f"{machine}.toml"
        config_file.write_text(f"ue_root = '{machine}_ue'\nproject = '{machine}.uproject'\n", encoding="utf-8")
        monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
        args = command_args(command, tmp_path)
        if command == "train":
            args += ["--worker.decimation", "[3,3]", "--task.rew_scale_alive", "0.75"]
        with pytest.raises(SessionBoundaryReached):
            COMMANDS[command](args)
    first, second = captured
    assert first.session.worker_executable != second.session.worker_executable
    assert first.session.worker_args[0] != second.session.worker_args[0]
    assert first.worker.decimation == second.worker.decimation == (3, 3)
    assert to_jsonable(first.task)["rew_scale_alive"] == to_jsonable(second.task)["rew_scale_alive"] == 0.75
    first_payload, second_payload = to_jsonable(first), to_jsonable(second)
    for payload in (first_payload, second_payload):
        del payload["session"]
        del payload["normalized_hash"]
    assert first_payload == second_payload
