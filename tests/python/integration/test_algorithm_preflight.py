"""Reject incompatible RSL training objectives before starting a Worker or creating a Run."""

import json
from dataclasses import replace
from pathlib import Path
from typing import cast
from unittest.mock import Mock

import pytest
import torch

from uerl import ConfigError, UEWorkerSession
from uerl.cli.main import main
from uerl.core.config.snapshot import resolved_config_to_yaml
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.tasks.phantomx import PHANTOMX_TASK_ID
from uerl.training import build_rsl_rl_train_config, build_run_config, run_training
from uerl.training.rsl_rl.time_aware_ppo import PHANTOMX_PHYSICAL_TIME_OBJECTIVE

ALGORITHM = "runner.parameters.algorithm_class_name"
PPO = "rsl_rl.algorithms.ppo:PPO"
FAST = "uerl.training.rsl_rl.fast_ppo:FastPPO"
TIMED = "uerl.training.rsl_rl.time_aware_ppo:TimeAwarePPO"


@pytest.mark.parametrize(
    ("task", "algorithm"),
    [
        (PHANTOMX_TASK_ID, PPO),
        (PHANTOMX_TASK_ID, FAST),
        (PHANTOMX_TASK_ID, "rsl_rl.algorithms.PPO"),
        (PHANTOMX_TASK_ID, "PPO"),
        (CARTPOLE_TASK_ID, TIMED),
    ],
)
def test_invalid_algorithm_fails_before_worker_or_output(
    task: str, algorithm: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.chdir(tmp_path)
    opened = Mock(side_effect=AssertionError("Worker reached"))
    monkeypatch.setattr(UEWorkerSession, "open", opened)
    option = [f"--{ALGORITHM}", algorithm]
    for command in (["check", "task", task], ["train", "--task", task, "--session.mode", "attach"]):
        assert main([*command, *option]) == 1
        output = capsys.readouterr().out
        assert ALGORITHM in output and "reference_dt_s" in output and algorithm in output
    config = build_run_config(task, overrides={ALGORITHM: algorithm, "logging.run_directory": str(tmp_path / "train")})
    with pytest.raises(ConfigError) as exc:
        run_training(config)
    assert exc.value.path == ALGORITHM
    opened.assert_not_called()
    assert not list(tmp_path.iterdir())


@pytest.mark.parametrize("dt", [True, "0.02"])
def test_programmatic_reference_interval_rejects_non_numbers(dt: object, monkeypatch: pytest.MonkeyPatch) -> None:
    opened = Mock(side_effect=AssertionError("Worker reached"))
    monkeypatch.setattr(UEWorkerSession, "open", opened)
    config = build_run_config(PHANTOMX_TASK_ID)
    task = replace(config.task, reference_dt_s=cast(float, dt))
    with pytest.raises(ConfigError) as exc:
        run_training(replace(config, task=task))
    assert exc.value.path == "task.reference_dt_s"
    opened.assert_not_called()


def test_invalid_recorded_algorithm_rejected_before_resume_or_debug_output(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    opened = Mock(side_effect=AssertionError("Worker reached"))
    monkeypatch.setattr(UEWorkerSession, "open", opened)
    config = build_run_config(PHANTOMX_TASK_ID, overrides={ALGORITHM: PPO})
    source = tmp_path / "source"
    source.mkdir()
    (source / "resolved_config.yaml").write_text(resolved_config_to_yaml(config), encoding="utf-8")
    torch.save({"infos": {}}, source / "model_final.pt")
    original = {p.name: p.read_bytes() for p in source.iterdir()}
    for command in (
        ["check", "task", PHANTOMX_TASK_ID, "--run", str(source)],
        [
            "train",
            "--task",
            PHANTOMX_TASK_ID,
            "--resume",
            str(source),
            "--debug-trace",
            str(tmp_path / "debug.yaml"),
            "--run-dir",
            str(tmp_path / "new"),
        ],
    ):
        assert main(command) == 1
        output = capsys.readouterr().out
        assert ALGORITHM in output and "reference_dt_s" in output
    opened.assert_not_called()
    assert list(tmp_path.iterdir()) == [source]
    assert {p.name: p.read_bytes() for p in source.iterdir()} == original


@pytest.mark.parametrize(
    ("task", "configured", "effective", "debug", "objective", "dt"),
    [
        (CARTPOLE_TASK_ID, PPO, FAST, "DebugPPO", "per_step", None),
        (PHANTOMX_TASK_ID, TIMED, TIMED, "DebugTimeAwarePPO", PHANTOMX_PHYSICAL_TIME_OBJECTIVE, 0.02),
    ],
)
def test_report_matches_training_and_debug_without_changing_the_recipe(
    task: str,
    configured: str,
    effective: str,
    debug: str,
    objective: str,
    dt: float | None,
    capsys: pytest.CaptureFixture[str],
) -> None:
    config = build_run_config(task)
    recipe = resolved_config_to_yaml(config)
    assert main(["check", "task", task, "--json"]) == 0
    report = json.loads(capsys.readouterr().out)
    assert report["algorithm"] == {
        "configured": configured,
        "effective": effective,
        "objective": objective,
        "reference_dt_s": dt,
    }
    assert report["config_hash"] == config.normalized_hash
    assert build_rsl_rl_train_config(config)["algorithm"]["class_name"] == configured
    training = build_rsl_rl_train_config(config, mode="train")["algorithm"]
    traced = build_rsl_rl_train_config(config, mode="debug")["algorithm"]
    assert training["class_name"] == effective
    assert traced["class_name"] == f"uerl.training.rsl_rl.debug_ppo:{debug}"
    assert training.get("reference_dt_s") == traced.get("reference_dt_s") == dt
    assert resolved_config_to_yaml(config) == recipe


def test_external_algorithm_is_not_imported_or_silently_replaced(capsys: pytest.CaptureFixture[str]) -> None:
    external = "external_example:PPO"
    assert main(["check", "task", CARTPOLE_TASK_ID, "--json", f"--{ALGORITHM}", external]) == 0
    report = json.loads(capsys.readouterr().out)
    assert report["algorithm"]["effective"] == external
    assert report["algorithm"]["objective"] == "external_unverified"


def test_fresh_training_uses_one_recipe_per_command(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    from uerl.tasks.phantomx.registration import create_phantomx_registration
    from uerl.tasks.registry import TaskRegistry

    registration = create_phantomx_registration()
    valid = registration.runner_config_factory()
    invalid = replace(valid, parameters={**valid.parameters, "algorithm_class_name": PPO})
    factory = Mock(side_effect=[valid, invalid])
    registry = TaskRegistry()
    registration = replace(registration, task_id="Changing-Recipe-v0", runner_config_factory=factory)
    registry.register(registration)
    monkeypatch.setattr("uerl.application.run_config.create_default_registry", lambda: registry)
    monkeypatch.setattr("uerl.training.runner.create_default_registry", lambda: registry)
    monkeypatch.chdir(tmp_path)

    class SessionReached(Exception):
        pass

    opened = Mock(side_effect=SessionReached)
    monkeypatch.setattr(UEWorkerSession, "open", opened)
    command = ["train", "--task", registration.task_id, "--session.mode", "attach"]
    with pytest.raises(SessionReached):
        main([*command, "--run-dir", "first"])
    assert factory.call_count == 1
    assert opened.call_args.args[0].runner.parameters["algorithm_class_name"] == TIMED
    assert f"effective={TIMED}" in capsys.readouterr().out
    assert main(command) == 1
    assert ALGORITHM in capsys.readouterr().out
    assert factory.call_count == 2
    assert not (tmp_path / "runs").exists()
    monkeypatch.setattr("uerl.application.run_config.create_default_registry", TaskRegistry)
    assert main(command) == 1
    assert "unknown Task" in capsys.readouterr().out
    opened.assert_called_once()
