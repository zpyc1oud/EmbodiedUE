from __future__ import annotations

import json
import sys
from pathlib import Path

from kinegen.policy.artifact import PolicyArtifact
from scripts.testing.test_runner_support import TestRun
from tests.e2e.support.worker_runner import run_owned_command, ue_cmd, uproject

REPO = Path(__file__).resolve().parents[2]
GAME_CASE = "UERL.E2E.Policy.FreshExport"


def test_fresh_declared_input_policy_trains_exports_and_runs_in_game(tmp_path: Path) -> None:
    run = tmp_path / "run"
    artifact = tmp_path / "fresh.onnx"
    fields = [f"robot.joint.{joint}.joint_{kind}" for joint in ("pole", "cart") for kind in ("position", "velocity")]
    inputs = json.dumps(
        [
            {
                "name": "state",
                "provider_id": "uerl.state",
                "provider_version": 1,
                "parameters": {"fields": fields},
            }
        ]
    )
    executable = ue_cmd()
    project_path = uproject()
    host = ["--ue-executable", executable, "--project", project_path]
    train = run_owned_command(
        [
            sys.executable,
            "-m",
            "kinegen.cli.train",
            *host,
            "--task",
            "KineGen-CartPole-Direct",
            "--num-envs",
            "2",
            "--max-iterations",
            "1",
            "--device",
            "cpu",
            "--run-dir",
            str(run),
            "--worker.inputs",
            inputs,
        ],
        cwd=REPO,
        timeout=480,
    )
    assert train.returncode == 0, train.stdout + train.stderr
    assert (run / "model_final.pt").is_file()
    export = run_owned_command(
        [
            sys.executable,
            "-m",
            "kinegen.cli.export",
            "--run",
            str(run),
            "--output",
            str(artifact),
        ],
        cwd=REPO,
        timeout=480,
    )
    assert export.returncode == 0, export.stdout + export.stderr
    policy = PolicyArtifact.read(artifact)
    assert policy.frame_layout and policy.output_layout
    assert len(policy.input_requirements) == 1
    assert [f.name for f in policy.input_requirements[0].fields] == fields
    validation = TestRun(tmp_path / "game", ["fresh policy game inference"], 180)
    log = validation.directory / "game.log"
    assert (
        validation.run(
            0,
            [
                executable,
                project_path,
                "/Engine/Maps/Entry",
                "-unattended",
                "-nullrhi",
                "-nosound",
                "-NoSplash",
                f"-uerlinputartifact={artifact}",
                f"-abslog={log}",
                f"-ExecCmds=Automation RunTests {GAME_CASE};Quit",
            ],
        )
        == 0
    )
    assert validation.check_automation(0, log, 1, required_names=(GAME_CASE,)) == 0
