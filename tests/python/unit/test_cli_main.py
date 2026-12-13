"""Consolidated CLI unit tests: dispatcher, check, discovery, runs, flags, and user-input failures."""

from __future__ import annotations

import json
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest

from uerl import training
from uerl.cli import check, runs
from uerl.cli import config as config_cli
from uerl.cli import export as export_cli
from uerl.cli import main as cli
from uerl.cli import play as play_cli
from uerl.cli import tasks as tasks_cli
from uerl.cli import train as train_cli
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.training import build_run_config

# ---------------------------------------------------------------------------
# Unified CLI dispatcher
# ---------------------------------------------------------------------------


def test_unified_tasks_command_forwards_arguments(capsys: pytest.CaptureFixture[str]) -> None:
    assert cli.main(["tasks", "--filter", "CartPole", "--json"]) == 0

    rows = json.loads(capsys.readouterr().out)
    assert [row["task_id"] for row in rows] == ["UERL-CartPole-Direct-v0"]


@pytest.mark.parametrize("argv", [[], ["--help"]])
def test_unified_command_help_outputs_usage(argv: list[str], capsys: pytest.CaptureFixture[str]) -> None:
    assert cli.main(argv) == 0
    assert "uerl" in capsys.readouterr().out


def test_unified_new_command_forwards_arguments(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    assert (
        cli.main(
            [
                "new",
                "robot",
                "arm2",
                "--asset",
                "/Game/Robots/Arm2/SK_Arm2",
                "--output-dir",
                str(tmp_path),
            ]
        )
        == 0
    )
    assert (tmp_path / "src" / "uerl" / "assets" / "robots" / "arm2.py").exists()
    capsys.readouterr()


def test_unified_new_command_generates_external_cartpole_package(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    assert (
        cli.main(
            [
                "new",
                "external-cartpole",
                "balance-demo",
                "--output-dir",
                str(tmp_path / "balance-demo"),
            ]
        )
        == 0
    )

    assert (tmp_path / "balance-demo" / "pyproject.toml").exists()
    assert "generated external-cartpole" in capsys.readouterr().out


def test_external_cartpole_help_matches_the_documented_command(capsys: pytest.CaptureFixture[str]) -> None:
    with pytest.raises(SystemExit) as exc:
        cli.main(["new", "external-cartpole", "--help"])

    assert exc.value.code == 0
    assert "usage: uerl new external-cartpole" in capsys.readouterr().out


def test_unified_command_rejects_unknown_subcommand() -> None:
    with pytest.raises(SystemExit):
        cli.main(["unknown"])


# ---------------------------------------------------------------------------
# Task preflight check
# ---------------------------------------------------------------------------


def test_task_check_json_resolves_registry_config_and_runtime(capsys: pytest.CaptureFixture[str]) -> None:
    assert check.main(["task", CARTPOLE_TASK_ID, "--json"]) == 0

    report = json.loads(capsys.readouterr().out)
    assert report["task_id"] == CARTPOLE_TASK_ID
    assert report["actuator_count"] == 1
    assert len(report["config_hash"]) == 64
    assert report["capabilities"]["train"]["status"] == "unknown"
    assert report["capabilities"]["evaluate"]["status"] == "unknown"
    assert report["capabilities"]["export"]["status"] == "unknown"
    assert "RobotSpec" in report["capabilities"]["export"]["reason"]


def test_task_check_text_reports_capabilities(capsys: pytest.CaptureFixture[str]) -> None:
    assert check.main(["task", CARTPOLE_TASK_ID]) == 0

    output = capsys.readouterr().out
    assert "capabilities train=unknown" in output
    assert "evaluate=unknown" in output
    assert "export=unknown" in output


def test_task_check_unknown_id_returns_candidates(capsys: pytest.CaptureFixture[str]) -> None:
    assert check.main(["task", "UERL-CartPole-Direct-v9"]) == 1

    output = capsys.readouterr().out
    assert "unknown Task" in output
    assert "UERL-CartPole-Direct-v0" in output
    assert "uerl tasks" in output


# ---------------------------------------------------------------------------
# Task & config discovery
# ---------------------------------------------------------------------------


def test_tasks_json_lists_stable_filtered_rows(capsys: pytest.CaptureFixture[str]) -> None:
    assert tasks_cli.main(["--filter", "phantomx", "--json"]) == 0

    rows = json.loads(capsys.readouterr().out)
    assert [row["task_id"] for row in rows] == ["UERL-PhantomX-Walk-v0"]
    assert {"task_id", "robot_id", "environment_id", "slot_count", "map_path"} <= set(rows[0])


@pytest.mark.parametrize("variant", ["ContinuousTerrain", "DiscreteTerrain", "Pursuit"])
def test_removed_phantomx_tasks_do_not_redirect_to_walk(
    variant: str, capsys: pytest.CaptureFixture[str], monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(training, "run_training", lambda *a, **kw: pytest.fail("unexpected launch"))
    task_id = f"UERL-PhantomX-{variant}-v0"
    assert cli.main(["train", "--task", task_id, "--session.mode", "attach"]) == 1
    output = capsys.readouterr().out
    assert "unknown Task" in output and task_id in output
    assert "UERL-PhantomX-Walk-v0" in output


def test_tasks_table_identifies_the_robot_by_asset(capsys: pytest.CaptureFixture[str]) -> None:
    assert tasks_cli.main(["--filter", "phantomx"]) == 0

    table = capsys.readouterr().out
    assert "SK_PhantomX" in table
    assert "uerl.robot.skeletal_mesh" not in table


def test_config_json_uses_the_typed_resolver(capsys: pytest.CaptureFixture[str]) -> None:
    assert config_cli.main(["--task", CARTPOLE_TASK_ID, "--runner.max_iterations", "3", "--json"]) == 0

    config = json.loads(capsys.readouterr().out)
    assert config["task_id"] == CARTPOLE_TASK_ID
    assert config["runner"]["max_iterations"] == 3
    assert len(config["normalized_hash"]) == 64


# ---------------------------------------------------------------------------
# Runs listing
# ---------------------------------------------------------------------------


def _write_run(root: Path, task_id: str, name: str, checkpoint: str) -> None:
    run_directory = root / task_id / name
    if checkpoint == "model_final.pt":
        run_directory.mkdir(parents=True)
        (run_directory / checkpoint).write_bytes(b"final")
    else:
        saved = run_directory / "rsl_rl"
        saved.mkdir(parents=True)
        (saved / checkpoint).write_bytes(b"intermediate")
    (run_directory / "command.txt").write_text("train\n", encoding="utf-8")


def test_runs_lists_newest_first_with_the_resumable_checkpoint(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    task_id = "UERL-PhantomX-Walk-v0"
    _write_run(tmp_path, task_id, "20260923-140000-walk", "model_50.pt")
    _write_run(tmp_path, task_id, "20260923-150000-walk", "model_final.pt")
    _write_run(tmp_path, "UERL-CartPole-Direct-v0", "20260923-160000-smoke", "model_final.pt")

    assert runs.main(["--root", str(tmp_path), "--task", task_id, "--json"]) == 0

    rows = json.loads(capsys.readouterr().out)
    assert [row["checkpoint"] for row in rows] == ["model_final.pt", "rsl_rl/model_50.pt"]
    assert all(row["task_id"] == task_id for row in rows)


# ---------------------------------------------------------------------------
# Common CLI flags
# ---------------------------------------------------------------------------


def test_train_common_flags_override_task_defaults(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    captured = []

    def fake_run(config: Any, *, terrain_level: Any = None) -> SimpleNamespace:
        del terrain_level
        captured.append(config)
        return SimpleNamespace(
            task_id=config.task_id,
            iterations=config.runner.max_iterations,
            checkpoint=tmp_path / "model_final.pt",
            metrics_directory=tmp_path / "rsl_rl",
            normalized_hash=config.normalized_hash,
        )

    monkeypatch.setattr(training, "run_training", fake_run)

    assert (
        train_cli.main(
            [
                "--task",
                CARTPOLE_TASK_ID,
                "--session.mode",
                "attach",
                "--run-dir",
                str(tmp_path),
                "--num-envs",
                "8",
                "--seed",
                "3",
                "--device",
                "cuda:0",
                "--max-iterations",
                "2",
            ]
        )
        == 0
    )

    config = captured[0]
    assert config.worker.slot_count == 8
    assert config.worker.run_seed == 3
    assert config.runner.device == "cuda:0"
    assert config.runner.max_iterations == 2


def test_common_flag_rejects_the_same_dotted_path() -> None:
    with pytest.raises(SystemExit):
        train_cli.main(
            [
                "--task",
                CARTPOLE_TASK_ID,
                "--device",
                "cpu",
                "--runner.device",
                "cuda:0",
            ]
        )


# ---------------------------------------------------------------------------
# Actionable user-input failures
# ---------------------------------------------------------------------------


def test_unknown_task_reports_candidates_before_launching_ue(capsys: pytest.CaptureFixture[str]) -> None:
    assert train_cli.main(["--task", "UERL-PhantomX-Wlak-v0"]) == 1

    output = capsys.readouterr().out
    assert "[FAIL] unknown Task 'UERL-PhantomX-Wlak-v0'" in output
    assert "uerl tasks" in output
    assert "UERL-PhantomX-Walk-v0" in output


def test_unknown_override_path_names_the_path_and_the_preview_command(capsys: pytest.CaptureFixture[str]) -> None:
    assert config_cli.main(["--task", "UERL-PhantomX-Walk-v0", "--runner.devcie", "cuda:0"]) == 1

    output = capsys.readouterr().out
    assert "[FAIL] config --runner.devcie" in output
    assert "uerl config" in output


def test_missing_run_directory_reports_the_resolved_path(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    assert play_cli.main(["--task", "UERL-PhantomX-Walk-v0", "--run", str(tmp_path / "absent")]) == 1

    assert "[FAIL] Run directory not found" in capsys.readouterr().out


def test_export_missing_robot_runtime_reports_yaml_input(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    import torch

    from uerl.core.config.snapshot import CHECKPOINT_CONFIG_KEY, resolved_config_to_yaml

    config = build_run_config(CARTPOLE_TASK_ID, overrides={"session.mode": "attach", "worker.slot_count": "1"})
    snapshot = resolved_config_to_yaml(config)
    checkpoint = tmp_path / "model_final.pt"
    torch.save({"infos": {CHECKPOINT_CONFIG_KEY: snapshot}}, checkpoint)
    (tmp_path / "resolved_config.yaml").write_text(snapshot, encoding="utf-8")
    (tmp_path / "export_contract.yaml").write_text("schema_version: 2\n", encoding="utf-8")

    with pytest.raises(SystemExit) as error:
        export_cli.main(
            [
                "--checkpoint",
                str(checkpoint),
                "--output",
                str(tmp_path / "policy.uerlpol"),
                "--robot-runtime",
                str(tmp_path / "missing-runtime.yaml"),
            ]
        )

    assert error.value.code == 2
    output = capsys.readouterr().err
    assert "--robot-runtime must point to an existing YAML file" in output
    assert "existing YAML or JSON file" not in output


def test_unified_version_matches_installed_package_metadata(capsys: pytest.CaptureFixture[str]) -> None:
    assert cli.main(["--version"]) == 0
    output = capsys.readouterr().out.strip()
    assert output.startswith("uerl ")
    assert output != "uerl 0.0.0-dev"
