"""Check offline export contract and capability preflight without launching Unreal Engine."""

from __future__ import annotations

from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from uerl import DirectTask
from uerl.application.run_config import RunConfigSource
from uerl.cli import export as export_cli
from uerl.runtime import session as session_module
from uerl.tasks.cartpole import CARTPOLE_TASK_ID, create_cartpole_registration
from uerl.training import build_run_config


def _prepare_saved_run_with_contract(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    *,
    contract_task_id: str | None = CARTPOLE_TASK_ID,
    task: DirectTask | None = None,
    write_contract: bool = True,
) -> tuple[Path, Path, Path]:
    from uerl.core.mdp.plan import PLAN_VERSION, ActionPlan, ObservationPlan, PlanOp
    from uerl.policy.artifact import ArtifactTiming, ControlInterface
    from uerl.training import build_rsl_rl_train_config, robot_runtime_from_config
    from uerl.training.export_contract import (
        EXPORT_CONTRACT_FILENAME,
        ActorRecipe,
        ExportContract,
        write_export_contract,
    )

    run_dir = tmp_path / "run"
    run_dir.mkdir(parents=True)
    checkpoint = run_dir / "model_final.pt"
    checkpoint.write_bytes(b"checkpoint placeholder")
    output = run_dir / "exported" / "cartpole.uerlpol"
    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={
            "worker.slot_count": "1",
            "logging.run_directory": str(run_dir),
        },
    )
    if write_contract:
        contract = ExportContract(
            task_id=contract_task_id or CARTPOLE_TASK_ID,
            actor=ActorRecipe.from_train_config(build_rsl_rl_train_config(config)),
            robot_id=config.worker.robot_id,
            observation_plan=ObservationPlan(
                state_requirements=("robot.joint.cart.joint_position",),
                ops=(
                    PlanOp(
                        op="select",
                        inputs=(),
                        output="joint",
                        width=4,
                        params={"field": "robot.joint.cart.joint_position"},
                    ),
                ),
                groups={"policy": ("joint",)},
                group_widths={"policy": 4},
                plan_version=PLAN_VERSION,
            ),
            action_plan=ActionPlan(
                ops=(
                    PlanOp(op="policy_action", inputs=(), output="raw", width=1),
                    PlanOp(op="clip", inputs=("raw",), output="cmd", width=1, params={"low": -1.0, "high": 1.0}),
                ),
                command_fields=("cmd",),
                policy_width=1,
                plan_version=PLAN_VERSION,
            ),
            input_requirements=(),
            observation_group_widths={"policy": 4},
            num_actions=1,
            robot_runtime=robot_runtime_from_config(config),
            timing=ArtifactTiming(config.worker.physics_dt, *config.worker.decimation),
            control_interface=ControlInterface(kind="custom", channels=()),
        )
        write_export_contract(run_dir / EXPORT_CONTRACT_FILENAME, contract)
    registration = create_cartpole_registration()
    if task is not None:
        registration = replace(registration, task_factory=Mock(return_value=task))
    source = RunConfigSource(registration)
    monkeypatch.setattr("uerl.application.run_config.find_run_directory_for_checkpoint", lambda _: run_dir)
    monkeypatch.setattr("uerl.application.run_config.load_run_config_source", lambda *args, **kwargs: source)
    return run_dir, checkpoint, output


def test_known_unsupported_export_fails_before_offline_exporter(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    _, checkpoint, output = _prepare_saved_run_with_contract(monkeypatch, tmp_path, task=DirectTask())

    def unexpected_export(**kwargs: object) -> None:
        del kwargs
        pytest.fail("known unsupported export reached export_policy_offline")

    monkeypatch.setattr("uerl.training.export.export_policy_offline", unexpected_export)

    assert export_cli.main(["--checkpoint", str(checkpoint), "--output", str(output)]) == 1

    output_text = capsys.readouterr().out
    assert "[FAIL] config --task.capabilities.export" in output_text
    assert "no Manager-generated" in output_text
    assert not output.exists()


def test_missing_export_contract_fails_without_opening_ue(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    _, checkpoint, output = _prepare_saved_run_with_contract(monkeypatch, tmp_path, write_contract=False)

    def unexpected_open(*args: object, **kwargs: object) -> None:
        del args, kwargs
        pytest.fail("export must never open UERLSession")

    monkeypatch.setattr(session_module.UERLSession, "open", classmethod(unexpected_open))

    assert export_cli.main(["--checkpoint", str(checkpoint), "--output", str(output)]) == 1
    assert "export_contract.yaml" in capsys.readouterr().out
    assert not output.exists()


def test_offline_export_skips_session_open_and_defaults_to_uerlpol(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    """Offline export writes .uerlpol directly from export_contract.yaml without starting UE."""

    run_dir, checkpoint, _ = _prepare_saved_run_with_contract(monkeypatch, tmp_path)

    def unexpected_open(*args: object, **kwargs: object) -> None:
        del args, kwargs
        pytest.fail("offline export must not open UERLSession")

    fake_artifact = SimpleNamespace(
        task_id=CARTPOLE_TASK_ID,
        robot_id="uerl.robot.cartpole",
        onnx=b"fake-onnx-bytes",
    )
    captured: dict[str, object] = {}

    def fake_offline_export(**kwargs: object) -> SimpleNamespace:
        captured.update(kwargs)
        return fake_artifact

    monkeypatch.setattr(session_module.UERLSession, "open", classmethod(unexpected_open))
    monkeypatch.setattr("uerl.training.export.export_policy_offline", fake_offline_export)

    result = export_cli.main(["--checkpoint", str(checkpoint)])

    assert result == 0
    assert captured["checkpoint"] == checkpoint
    assert captured["output"] == run_dir / "exported" / f"{CARTPOLE_TASK_ID}.uerlpol"
    assert "mode=offline" in capsys.readouterr().out


def test_online_flag_is_rejected(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    """Legacy --online flag is removed and rejected by CLI parsing."""

    _, checkpoint, output = _prepare_saved_run_with_contract(monkeypatch, tmp_path)
    with pytest.raises(SystemExit) as exc_info:
        export_cli.main(["--checkpoint", str(checkpoint), "--output", str(output), "--online"])
    assert exc_info.value.code == 2


def test_offline_export_rejects_mismatched_contract_task_id(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    """Offline export refuses an export_contract.yaml whose task_id differs from the Run."""

    _, checkpoint, output = _prepare_saved_run_with_contract(
        monkeypatch,
        tmp_path,
        contract_task_id="Other-Task-v0",
    )

    result = export_cli.main(["--checkpoint", str(checkpoint), "--output", str(output)])

    assert result == 1
    assert "does not match resolved Run" in capsys.readouterr().out
