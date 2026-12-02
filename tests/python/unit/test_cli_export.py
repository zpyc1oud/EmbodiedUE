"""Check offline export contract and capability preflight without launching Unreal Engine."""

from __future__ import annotations

from collections.abc import Mapping
from pathlib import Path
from types import SimpleNamespace

import pytest

from uerl import DirectTask
from uerl.application.run_config import RunConfig
from uerl.cli import export as export_cli
from uerl.core.config import ResolvedRunConfig
from uerl.core.direct.capabilities import CapabilityStatus, TaskCapabilities, TaskCapability
from uerl.runtime import session as session_module
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.training import build_run_config


class _UnknownExportTask(DirectTask):
    """Represent a Manager Task that remains unproven before RobotSpec binding."""

    def __init__(self) -> None:
        super().__init__()

    @property
    def capabilities(self) -> TaskCapabilities:
        return TaskCapabilities(
            train=TaskCapability(CapabilityStatus.SUPPORTED),
            evaluate=TaskCapability(CapabilityStatus.SUPPORTED),
            export=TaskCapability(CapabilityStatus.UNKNOWN, "Manager export equivalence is not established"),
        )


class _RunConfigSource:
    def __init__(self, config: ResolvedRunConfig) -> None:
        self.config = config

    def resolve(self, overrides: Mapping[str, str]) -> RunConfig:
        del overrides
        return RunConfig(self.config, self.config.normalized_hash, False, "test Run config")


def _prepare_saved_run_with_contract(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    *,
    contract_task_id: str | None = CARTPOLE_TASK_ID,
    task: DirectTask | None = None,
    write_contract: bool = True,
) -> tuple[Path, Path, Path]:
    from uerl.core.mdp.plan import PLAN_VERSION, ActionPlan, ObservationPlan, PlanOp
    from uerl.policy.artifact import ControlInterface, RobotRuntime, RobotRuntimeActuator
    from uerl.training.export_contract import EXPORT_CONTRACT_FILENAME, ExportContract, write_export_contract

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
            control_interface=ControlInterface(kind="custom", channels=()),
        )
        write_export_contract(run_dir / EXPORT_CONTRACT_FILENAME, contract)
    source = _RunConfigSource(config)
    selected_task = task if task is not None else _UnknownExportTask()

    class _CartPoleReg:
        def resolve(self, task_id: str) -> SimpleNamespace:
            return SimpleNamespace(task_id=task_id, robot_id=config.worker.robot_id)

        def create_task(self, task_id: str, cfg: object) -> DirectTask:
            del task_id, cfg
            return selected_task

        def create_curriculum(self, *args: object, **kwargs: object) -> None:
            del args, kwargs
            return None

    monkeypatch.setattr(export_cli, "find_run_directory_for_checkpoint", lambda _: run_dir)
    monkeypatch.setattr(export_cli, "load_run_config_source", lambda *args, **kwargs: source)
    monkeypatch.setattr("uerl.tasks.registry.create_default_registry", lambda: _CartPoleReg())
    monkeypatch.setattr(
        "uerl.training.robot_runtime_from_config",
        lambda cfg: RobotRuntime(
            actuators=(
                RobotRuntimeActuator(
                    joint="cart",
                    stiffness=0.0,
                    damping=1.0,
                    effort_limit=100.0,
                    default_position=0.0,
                ),
            )
        ),
    )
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

    monkeypatch.setattr(export_cli, "export_policy_offline", unexpected_export)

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
    monkeypatch.setattr(export_cli, "export_policy_offline", fake_offline_export)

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
