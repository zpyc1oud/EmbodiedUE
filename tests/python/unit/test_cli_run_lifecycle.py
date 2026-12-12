"""Verify the training CLI's explicit Run and resume contract."""

from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest
import torch

from tests.python.run_config_files import write_resolved_config
from uerl import training
from uerl.cli import train
from uerl.core.config.canonical import to_jsonable
from uerl.core.mdp.lib.curriculum import TerrainLevelTerm
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.training.checkpoint import TrainingOptions
from uerl.training.rsl_rl.runner import TRAINING_OPTIONS_KEY


def test_train_resume_resolves_source_and_writes_new_run_command(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    source = tmp_path / "source-run"
    source.mkdir()
    source_checkpoint = source / "model_final.pt"
    saved = training.build_run_config(
        CARTPOLE_TASK_ID,
        overrides={
            "worker.decimation": "[3,3]",
            "task.rew_scale_alive": "0.75",
        },
    )
    write_resolved_config(source, to_jsonable(saved))
    terrain = TerrainLevelTerm(num_levels=1, num_envs=saved.worker.slot_count, terrain_size_x=30.0)
    torch.save(
        {
            "actor_state_dict": {"weight": torch.zeros(1)},
            "critic_state_dict": {"weight": torch.zeros(1)},
            "optimizer_state_dict": {"state": {}, "param_groups": [{"params": [0], "lr": 0.001}]},
            "iter": 4,
            "infos": {
                "uerl_curriculum": {"terrain": dict(terrain.state_dict())},
                TRAINING_OPTIONS_KEY: TrainingOptions().to_dict(),
            },
        },
        source_checkpoint,
    )
    output = tmp_path / "new-run"
    captured = []

    def fake_run(
        config: Any,
        *,
        terrain_level: Any = None,
        freeze_observation_normalization: bool = False,
    ) -> SimpleNamespace:
        captured.append(config)
        return SimpleNamespace(
            task_id=config.task_id,
            iterations=1,
            checkpoint=output / "model_final.pt",
            metrics_directory=output / "rsl_rl",
            normalized_hash=config.normalized_hash,
        )

    monkeypatch.setattr(training, "run_training", fake_run)

    assert (
        train.main(
            [
                "--task",
                CARTPOLE_TASK_ID,
                "--session.mode",
                "attach",
                "--run-dir",
                str(output),
                "--resume",
                str(source),
                "--worker.decimation",
                "[3,3]",
                "--task.rew_scale_alive",
                "0.75",
                "--max-iterations",
                "7",
            ]
        )
        == 0
    )

    assert captured[0].logging.run_directory == output
    assert captured[0].runner.checkpoint == source_checkpoint
    assert captured[0].worker.decimation == (3, 3)
    assert captured[0].task.rew_scale_alive == 0.75
    assert captured[0].runner.max_iterations == 7
    command = (output / "command.txt").read_text(encoding="utf-8")
    assert "--task " + CARTPOLE_TASK_ID in command
    assert "--resume" in command and str(source) in command
    assert "--max-iterations 7" in command
    assert str(output) in command


@pytest.mark.parametrize("existing", ["export_contract.yaml", "model_final.pt", "rsl_rl/model_7.pt"])
def test_new_training_protects_previous_run_before_recording_command(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str], existing: str
) -> None:
    from unittest.mock import Mock

    files = {"command.txt": b"old command", existing: b"old data"}
    for name, content in files.items():
        path = tmp_path / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(content)
    start = Mock()
    monkeypatch.setattr(training, "run_training", start)
    status = train.main(["--task", CARTPOLE_TASK_ID, "--session.mode", "attach", "--run-dir", str(tmp_path)])
    assert status == 1
    assert "--run-dir" in capsys.readouterr().out
    start.assert_not_called()
    assert all((tmp_path / name).read_bytes() == content for name, content in files.items())
