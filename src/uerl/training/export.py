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
from typing import Any, Protocol, runtime_checkable

import numpy as np

from uerl.core.config.models import ResolvedRunConfig
from uerl.core.direct.manager_task import ManagerBasedTask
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
_PARITY_PROBE_SEED = 20260912
_PARITY_PROBE_COUNT = 2
_DEFAULT_PARITY_ATOL = 1.0e-4
_DEFAULT_PARITY_RTOL = 1.0e-4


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


@runtime_checkable
class _InferencePolicyProvider(Protocol):
    """Optional runner surface exposing the PyTorch inference policy for ORT parity checks."""

    def get_inference_policy(self, device: str | None = None) -> Any: ...


def _deterministic_probes(obs_width: int) -> tuple[np.ndarray, ...]:
    """Generate deterministic non-zero float32 probe observations without mutating global RNG."""

    rng = np.random.default_rng(_PARITY_PROBE_SEED)
    return tuple(rng.standard_normal((1, obs_width)).astype(np.float32) for _ in range(_PARITY_PROBE_COUNT))


def _validate_single_io_graph(session: Any) -> tuple[str, str]:
    """Reject multi-input or multi-output (e.g. recurrent) ONNX graphs and return IO names."""

    inputs = session.get_inputs()
    if len(inputs) != 1:
        names = [entry.name for entry in inputs]
        raise ConfigError(
            f"exported ONNX model has {len(inputs)} inputs ({names!r}); "
            "multi-input or recurrent policy models are not supported",
            code="EXPORT_UNSUPPORTED_RECURRENT_MODEL",
            path="onnx.input",
        )
    outputs = session.get_outputs()
    if len(outputs) != 1:
        names = [entry.name for entry in outputs]
        raise ConfigError(
            f"exported ONNX model has {len(outputs)} outputs ({names!r}); "
            "multi-output or recurrent policy models are not supported",
            code="EXPORT_UNSUPPORTED_RECURRENT_MODEL",
            path="onnx.output",
        )
    return str(inputs[0].name), str(outputs[0].name)


def _policy_device(policy: object) -> Any:
    """Return the torch.device of a Module policy without moving its parameters."""

    import torch

    if isinstance(policy, torch.nn.Module):
        first_param = next(policy.parameters(), None)
        if first_param is not None:
            return first_param.device
    return torch.device("cpu")


def _compare_pytorch_parity(
    *,
    runner: _InferencePolicyProvider,
    probes: tuple[np.ndarray, ...],
    ort_outputs: list[np.ndarray],
    atol: float,
    rtol: float,
) -> None:
    """Verify ONNX Runtime outputs match the runner's deterministic PyTorch inference policy."""

    import torch
    from tensordict import TensorDict

    policy = runner.get_inference_policy()
    device = _policy_device(policy)
    with torch.no_grad():
        for probe, ort_out in zip(probes, ort_outputs, strict=True):
            obs_td = TensorDict({"policy": torch.from_numpy(probe).to(device)}, batch_size=[1])
            torch_raw = policy(obs_td)
            torch_out = np.asarray(torch_raw.detach().cpu().numpy(), dtype=np.float32)
            if not np.all(np.isfinite(torch_out)) or not np.allclose(ort_out, torch_out, rtol=rtol, atol=atol):
                max_diff = float(np.max(np.abs(ort_out - torch_out)))
                raise ConfigError(
                    f"exported ONNX model failed PyTorch numerical parity check "
                    f"(max_abs_diff={max_diff:.6g}, atol={atol}, rtol={rtol})",
                    code="EXPORT_ONNX_PARITY_MISMATCH",
                    path="onnx",
                )


def _verify_exported_onnx(
    *,
    onnx_bytes: bytes,
    obs_width: int,
    action_width: int,
    runner: _OnnxExporter,
    atol: float = _DEFAULT_PARITY_ATOL,
    rtol: float = _DEFAULT_PARITY_RTOL,
) -> None:
    """Run ONNX Runtime IO checks, forward-pass validation, and PyTorch numerical parity."""

    import onnxruntime as ort

    session = ort.InferenceSession(onnx_bytes, providers=["CPUExecutionProvider"])
    input_name, output_name = _validate_single_io_graph(session)
    probes = _deterministic_probes(obs_width)
    ort_outputs: list[np.ndarray] = []
    for probe in probes:
        result = np.asarray(session.run([output_name], {input_name: probe})[0], dtype=np.float32)
        if result.shape[-1] != action_width or not np.all(np.isfinite(result)):
            raise ConfigError(
                f"exported ONNX model produced invalid output shape={result.shape} or non-finite values",
                code="EXPORT_ONNX_PARITY_MISMATCH",
                path="onnx",
            )
        ort_outputs.append(result)
    if isinstance(runner, _InferencePolicyProvider):
        _compare_pytorch_parity(runner=runner, probes=probes, ort_outputs=ort_outputs, atol=atol, rtol=rtol)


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
      2. read ONNX bytes and verify ONNX Runtime IO + PyTorch numerical parity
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
    if not isinstance(task, ManagerBasedTask):
        raise ConfigError(
            "policy export requires a ManagerBasedTask",
            code="TASK_CAPABILITY_UNSUPPORTED",
            path="task.capabilities.export",
        )
    observation_plan = task.observation_plan
    action_plan = task.action_plan
    resolved_control_interface = task.control_interface if control_interface is None else control_interface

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
                f"RSL-RL export_policy_to_onnx did not write {_DEFAULT_ONNX_FILENAME!r} under {temporary_root}"
            )
        # RSL-RL may emit external weight files; the artifact stores one self-contained
        # ONNX byte string, so inline any external tensors before packaging.
        import onnx
        from onnx.external_data_helper import convert_model_from_external_data

        model = onnx.load(str(onnx_path), load_external_data=True)
        convert_model_from_external_data(model)
        onnx_bytes = model.SerializeToString()

        referenced_state_fields = frozenset(observation_plan.state_requirements)
        policy_input_requirements = tuple(
            requirement
            for requirement in input_requirements
            if any(field.name in referenced_state_fields for field in requirement.fields)
        )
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
            input_requirements=policy_input_requirements,
        )
        artifact.validate()
        _verify_exported_onnx(
            onnx_bytes=onnx_bytes,
            obs_width=observation_plan.group_widths["policy"],
            action_width=action_plan.policy_width,
            runner=runner,
        )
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
    """Build a minimal ``VecEnv`` via the confined ``rsl_rl`` adapter package."""

    from uerl.training.rsl_rl.offline_vecenv import build_offline_export_vec_env
    from uerl.training.runner import ENVIRONMENT_DEVICE

    return build_offline_export_vec_env(
        direct_env_stub=_OfflineDirectEnvStub(),
        config=config,
        num_actions=contract.num_actions,
        observation_group_widths=contract.observation_group_widths,
        device=ENVIRONMENT_DEVICE,
    )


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
