"""Bind RSL-RL ONNX export output with a DirectTask into a .uerlpol artifact.

Uses ``OnPolicyRunner.export_policy_to_onnx`` directly. Does not traverse weights,
describe topology, or apply observation normalization (normalization is already
embedded in the exported ONNX graph).

The DirectTask owns the observation/action plans used by both training and
deployment, so export reads those plans directly from the bound task.
"""

from __future__ import annotations

import tempfile
from pathlib import Path
from typing import Any, Protocol

from uerl.core.config.models import ResolvedRunConfig
from uerl.core.direct.task import DirectTask
from uerl.core.inputs import ResolvedInput
from uerl.core.mdp.plan import ActionPlan, ObservationPlan
from uerl.errors import ConfigError
from uerl.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    ArtifactMetadata,
    ArtifactTiming,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)
from uerl.training.export_contract import ExportContract

# Default ONNX filename written by RSL-RL ``export_policy_to_onnx``.
_DEFAULT_ONNX_FILENAME = "policy.onnx"


def robot_runtime_from_config(config: ResolvedRunConfig) -> RobotRuntime:
    """Derive the deployment actuator segment from resolved Robot semantics."""

    semantics = config.worker.robot_semantics
    if semantics is None:
        raise ConfigError(
            "resolved Task has no Robot semantics for artifact export",
            code="MISSING_ROBOT_SEMANTICS",
            path="worker.robot_semantics",
        )
    return RobotRuntime(
        actuators=tuple(
            RobotRuntimeActuator(
                joint=actuator.joint,
                stiffness=actuator.stiffness,
                damping=actuator.damping,
                effort_limit=actuator.effort_limit,
                default_position=actuator.default_pos,
            )
            for actuator in semantics.actuators
        )
    )


class _OnnxExporter(Protocol):
    """Minimal surface required from RSL-RL ``OnPolicyRunner`` (or a test double)."""

    def export_policy_to_onnx(
        self,
        path: str,
        filename: str = "policy.onnx",
        verbose: bool = False,
    ) -> None: ...


def export_policy(
    *,
    task: DirectTask,
    runner: _OnnxExporter,
    output: Path,
    metadata: ArtifactMetadata,
    robot_runtime: RobotRuntime,
    timing: ArtifactTiming,
    task_id: str,
    robot_id: str,
    input_requirements: tuple[ResolvedInput, ...] = (),
    control_interface: ControlInterface | None = None,
) -> PolicyArtifact:
    """Bind plans from a DirectTask with RSL-RL ONNX bytes into a .uerlpol artifact.

    Key invariant: ``observation_plan`` / ``action_plan`` are taken as the
    **objects** held by ``task`` — not rebuilt from config. That object identity
    is the root of train/deploy consistency.

    Flow:
      1. ``runner.export_policy_to_onnx(tmp_dir)`` → ``policy.onnx`` (caller loads the checkpoint)
      2. read ONNX bytes
      3. write ``PolicyArtifact`` to ``output``
      4. clean up the temporary directory (success and failure)

    ArtifactMetadata has no timestamp fields — determinism is the default when
    the caller passes fixed ``metadata`` (same checkpoint → identical artifact
    bytes). No ``include_timestamps`` flag is needed.

    Export path: RSL-RL ``export_policy_to_onnx`` (ONNX). TorchScript fallback is
    not used; if ONNX export fails in-environment, document the failure and switch
    the artifact segment — never hand-roll weight serialization.
    """

    capabilities = task.capabilities
    print(f"[CAPABILITY] {capabilities.format()}")
    capabilities.require("export")
    observation_plan = task.observation_plan
    action_plan = task.action_plan
    resolved_control_interface = (
        task.control_interface if control_interface is None else control_interface
    )

    return _export_policy_artifact(
        observation_plan=observation_plan,
        action_plan=action_plan,
        runner=runner,
        output=output,
        metadata=metadata,
        robot_runtime=robot_runtime,
        timing=timing,
        task_id=task_id,
        robot_id=robot_id,
        control_interface=resolved_control_interface,
        input_requirements=input_requirements,
    )


def _export_policy_artifact(
    *,
    observation_plan: ObservationPlan,
    action_plan: ActionPlan,
    runner: _OnnxExporter,
    output: Path,
    metadata: ArtifactMetadata,
    robot_runtime: RobotRuntime,
    timing: ArtifactTiming,
    task_id: str,
    robot_id: str,
    control_interface: ControlInterface,
    input_requirements: tuple[ResolvedInput, ...] = (),
) -> PolicyArtifact:
    """Package already-approved plans and runner output into an artifact.

    The public export service checks Task capability before calling this helper.
    Keeping packaging separate also lets focused tests exercise the artifact
    format without pretending a test plan is a mathematically supported Task.
    """

    with tempfile.TemporaryDirectory(prefix="uerl-export-") as temporary_dir:
        temporary_root = Path(temporary_dir)
        runner.export_policy_to_onnx(str(temporary_root), filename=_DEFAULT_ONNX_FILENAME)
        onnx_path = temporary_root / _DEFAULT_ONNX_FILENAME
        if not onnx_path.is_file():
            raise FileNotFoundError(
                f"RSL-RL export_policy_to_onnx did not write {_DEFAULT_ONNX_FILENAME!r} "
                f"under {temporary_root}"
            )
        # RSL-RL may emit external weight files; the artifact stores one self-contained
        # ONNX byte string, so inline any external tensors before packaging.
        import onnx
        from onnx.external_data_helper import convert_model_from_external_data

        model = onnx.load(str(onnx_path), load_external_data=True)
        convert_model_from_external_data(model)
        onnx_bytes = model.SerializeToString()

        artifact = PolicyArtifact(
            format_version=ARTIFACT_FORMAT_VERSION,
            task_id=task_id,
            robot_id=robot_id,
            observation_plan=observation_plan,
            action_plan=action_plan,
            robot_runtime=robot_runtime,
            control_interface=control_interface,
            onnx=onnx_bytes,
            metadata=metadata,
            timing=timing,
            input_requirements=input_requirements,
        )
        artifact.validate()
        artifact.write(Path(output))
        return artifact


class _OfflineDirectEnvStub:
    """Minimal DirectEnv surface required by ``UERLOnPolicyRunner.load`` during offline export."""

    def curriculum_state_dict(self) -> dict[str, object]:
        return {}

    def load_curriculum_state_dict(self, state: object) -> None:
        del state

    def load_random_state_dict(self, state: object) -> None:
        del state


def _build_offline_export_vec_env(contract: ExportContract, config: ResolvedRunConfig) -> Any:
    """Build a minimal ``VecEnv`` implementing only the observation-shape surface."""

    import torch
    from rsl_rl.env import VecEnv
    from tensordict import TensorDict

    from uerl.training.runner import ENVIRONMENT_DEVICE

    class _OfflineExportVecEnv(VecEnv):  # type: ignore[misc]
        def __init__(self) -> None:
            self.direct_env = _OfflineDirectEnvStub()
            self.cfg = config
            self.num_envs = 1
            self.num_actions = contract.num_actions
            self.max_episode_length = 1
            self.device = ENVIRONMENT_DEVICE

        def get_observations(self) -> TensorDict:
            return TensorDict(
                {
                    name: torch.zeros((1, width), dtype=torch.float32, device=self.device)
                    for name, width in contract.observation_group_widths.items()
                },
                batch_size=[1],
                device=self.device,
            )

        def step(self, actions: torch.Tensor) -> tuple[TensorDict, torch.Tensor, torch.Tensor, dict[str, Any]]:
            del actions
            raise NotImplementedError("offline export environment does not step")

        def reset(self, *, seed: int | None = None) -> tuple[TensorDict, dict[str, Any]]:
            del seed
            return self.get_observations(), {}

    return _OfflineExportVecEnv()


def export_policy_offline(
    *,
    contract: ExportContract,
    checkpoint: Path,
    config: ResolvedRunConfig,
    output: Path,
    metadata: ArtifactMetadata,
    robot_runtime: RobotRuntime,
    timing: ArtifactTiming,
) -> PolicyArtifact:
    """Export one checkpoint to ``.uerlpol`` using a persisted ``ExportContract`` without starting UE."""

    from uerl.training.rsl_rl import UERLOnPolicyRunner
    from uerl.training.runner import build_rsl_rl_train_config, resolve_runner_device

    vec_env = _build_offline_export_vec_env(contract, config)
    runner_device = resolve_runner_device(config.runner.device)
    runner = UERLOnPolicyRunner(
        vec_env,
        build_rsl_rl_train_config(config),
        log_dir=None,
        device=runner_device,
    )
    runner.load(
        str(checkpoint),
        map_location=runner_device,
        restore_curriculum=False,
    )
    return _export_policy_artifact(
        observation_plan=contract.observation_plan,
        action_plan=contract.action_plan,
        runner=runner,
        output=output,
        metadata=metadata,
        robot_runtime=robot_runtime,
        timing=timing,
        task_id=contract.task_id,
        robot_id=contract.robot_id,
        control_interface=contract.control_interface,
        input_requirements=contract.input_requirements,
    )


__all__ = [
    "export_policy",
    "export_policy_offline",
    "robot_runtime_from_config",
]
