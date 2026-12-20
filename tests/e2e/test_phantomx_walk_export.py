from __future__ import annotations

import sys
from pathlib import Path

from kinegen.policy.artifact import PolicyArtifact
from kinegen.tasks.phantomx import PHANTOMX_TASK_ID
from tests.e2e.support.worker_runner import run_owned_command, ue_cmd, uproject

REPO_ROOT = Path(__file__).resolve().parents[2]


def test_phantomx_walk_export_produces_valid_onnx(tmp_path: Path) -> None:

    run_directory = tmp_path / "walk-export-train"
    train = run_owned_command(
        [
            sys.executable,
            "-m",
            "kinegen.cli.train",
            "--ue-executable",
            ue_cmd(),
            "--project",
            uproject(),
            "--task",
            PHANTOMX_TASK_ID,
            "--worker.slot_count",
            "1",
            "--worker.decimation",
            "[1,7]",
            "--runner.rollout_length",
            "4",
            "--runner.max_iterations",
            "1",
            "--logging.run_directory",
            str(run_directory),
        ],
        cwd=REPO_ROOT,
        timeout=480,
    )
    train_out = f"{train.stdout}\n{train.stderr}"
    assert train.returncode == 0, train_out[-6000:]
    checkpoint = run_directory / "model_final.pt"
    assert checkpoint.is_file()

    artifact_path = tmp_path / "phantomx_walk_composed.onnx"
    export = run_owned_command(
        [
            sys.executable,
            "-m",
            "kinegen.cli.export",
            "--task",
            PHANTOMX_TASK_ID,
            "--checkpoint",
            str(checkpoint),
            "--output",
            str(artifact_path),
        ],
        cwd=REPO_ROOT,
        timeout=480,
    )
    export_out = f"{export.stdout}\n{export.stderr}"
    assert export.returncode == 0, export_out[-6000:]
    assert artifact_path.is_file()
    artifact = PolicyArtifact.read(artifact_path)
    artifact.validate()
    assert artifact.observation_plan.group_widths["policy"] == 111
    assert not any("contact_force" in name for name in artifact.observation_plan.state_requirements)
    assert artifact.action_plan.policy_width == 18
