from __future__ import annotations

import tempfile
from pathlib import Path
from typing import Any, Protocol, runtime_checkable

import numpy as np

from kinegen.core.config.models import ResolvedRunConfig
from kinegen.core.config.robot import ActuatorConfig, ActuatorSpec
from kinegen.core.config.robot_config import JOINT_AXES, actuator_unit
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.task import DirectTask
from kinegen.core.inputs import ResolvedInput
from kinegen.core.mdp.plan import ActionPlan, ObservationPlan
from kinegen.errors import ConfigError
from kinegen.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    ArtifactMetadata,
    ArtifactTiming,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)
from kinegen.training.export_contract import EXPORT_CONTRACT_FILENAME, ExportContract

_DEFAULT_ONNX_FILENAME = "policy.onnx"
_PARITY_PROBE_SEED = 20260912
_PARITY_PROBE_COUNT = 2
_DEFAULT_PARITY_ATOL = 1.0e-4
_DEFAULT_PARITY_RTOL = 1.0e-4


def robot_runtime_from_config(config: ResolvedRunConfig) -> RobotRuntime:
    semantics = config.worker.robot_semantics
    if semantics is None:
        raise ConfigError(
            "resolved Task has no Robot semantics for artifact export",
            code="MISSING_ROBOT_SEMANTICS",
            path="worker.robot_semantics",
        )
    return robot_runtime_from_actuators(semantics.actuators)


def robot_runtime_from_actuators(actuators: tuple[ActuatorConfig | ActuatorSpec, ...]) -> RobotRuntime:
    return RobotRuntime(
        actuators=tuple(
            RobotRuntimeActuator(
                index=index,
                joint=actuator.joint,
                target_mode=actuator.target_mode,
                coordinate=actuator.coordinate,
                axis=JOINT_AXES[actuator.coordinate],
                unit=actuator_unit(actuator.coordinate, actuator.target_mode),
                stiffness=actuator.stiffness,
                damping=actuator.damping,
                effort_limit=actuator.effort_limit,
                default_position=actuator.default_pos,
            )
            for index, actuator in enumerate(actuators)
        )
    )


class _OnnxExporter(Protocol):
    def export_policy_to_onnx(
        self,
        path: str,
        filename: str = "policy.onnx",
        verbose: bool = False,
    ) -> None: ...


@runtime_checkable
class _InferencePolicyProvider(Protocol):
    def get_inference_policy(self, device: str | None = None) -> Any: ...


def _deterministic_probes(obs_width: int) -> tuple[np.ndarray, ...]:
    rng = np.random.default_rng(_PARITY_PROBE_SEED)
    return tuple(rng.standard_normal((1, obs_width)).astype(np.float32) for _ in range(_PARITY_PROBE_COUNT))


def _validate_single_io_graph(session: Any) -> tuple[str, str]:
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


def _require_runtime(bound: RobotRuntime, candidate: RobotRuntime) -> None:
    if candidate == bound:
        return
    mismatch = "robot_runtime.actuators"
    for i, (expected, actual) in enumerate(zip(bound.actuators, candidate.actuators, strict=False)):
        if expected != actual:
            values = actual.to_json()
            field = next(key for key, value in expected.to_json().items() if value != values[key])
            mismatch += f"[{i}].{field}"
            break
    raise ConfigError(
        f"robot runtime differs from the training export binding at {mismatch}",
        code="EXPORT_CONTRACT_MISMATCH",
        path=mismatch,
    )


def export_policy(
    *,
    task: DirectTask,
    runner: _OnnxExporter,
    output: Path | None,
    metadata: ArtifactMetadata,
    robot_runtime: RobotRuntime,
    timing: ArtifactTiming,
    task_id: str,
    robot_id: str,
    input_requirements: tuple[ResolvedInput, ...] = (),
    control_interface: ControlInterface | None = None,
) -> PolicyArtifact:
    capabilities = task.capabilities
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
    if task.robot_spec is None:
        raise ConfigError("missing robot binding", code="EXPORT_CONTRACT_MISMATCH", path="task.robot_spec")
    _require_runtime(robot_runtime_from_actuators(task.robot_spec.actuators), robot_runtime)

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
    output: Path | None,
    metadata: ArtifactMetadata,
    robot_runtime: RobotRuntime,
    timing: ArtifactTiming,
    task_id: str,
    robot_id: str,
    control_interface: ControlInterface,
    input_requirements: tuple[ResolvedInput, ...] = (),
) -> PolicyArtifact:
    with tempfile.TemporaryDirectory(prefix="kinegen-export-") as temporary_dir:
        temporary_root = Path(temporary_dir)
        runner.export_policy_to_onnx(str(temporary_root), filename=_DEFAULT_ONNX_FILENAME)
        onnx_path = temporary_root / _DEFAULT_ONNX_FILENAME
        if not onnx_path.is_file():
            raise FileNotFoundError(
                f"RSL-RL export_policy_to_onnx did not write {_DEFAULT_ONNX_FILENAME!r} under {temporary_root}"
            )
        import onnx
        from onnx.external_data_helper import convert_model_from_external_data

        model = onnx.load(str(onnx_path), load_external_data=True)
        convert_model_from_external_data(model)
        _strip_onnx_debug_metadata(model)
        raw_onnx_bytes = model.SerializeToString()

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
            onnx=raw_onnx_bytes,
            metadata=metadata,
            timing=timing,
            input_requirements=policy_input_requirements,
        )
        embedded_bytes = artifact.to_bytes()
        artifact = PolicyArtifact(
            format_version=artifact.format_version,
            task_id=artifact.task_id,
            robot_id=artifact.robot_id,
            observation_plan=artifact.observation_plan,
            action_plan=artifact.action_plan,
            robot_runtime=artifact.robot_runtime,
            control_interface=artifact.control_interface,
            onnx=embedded_bytes,
            metadata=artifact.metadata,
            timing=artifact.timing,
            input_requirements=artifact.input_requirements,
        )
        _verify_exported_onnx(
            onnx_bytes=embedded_bytes,
            obs_width=observation_plan.group_widths["policy"],
            action_width=action_plan.policy_width,
            runner=runner,
        )
        if output is not None:
            artifact.write(Path(output))
        return artifact


def _strip_onnx_debug_metadata(model: Any) -> None:
    for container in (model.metadata_props, *(node.metadata_props for node in model.graph.node)):
        for index in range(len(container) - 1, -1, -1):
            if container[index].key.startswith("pkg.torch.onnx."):
                del container[index]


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
    from .rsl_rl.offline_vecenv import load_actor_for_export

    _require_runtime(contract.robot_runtime, robot_runtime)
    _require_runtime(contract.robot_runtime, robot_runtime_from_config(config))
    if (
        config.task_id != contract.task_id
        or config.worker.robot_id != contract.robot_id
        or timing != contract.timing
        or timing != ArtifactTiming(config.worker.physics_dt, *config.worker.decimation)
    ):
        raise ConfigError(
            "task, robot runtime or timing differs from the training export binding",
            code="EXPORT_CONTRACT_MISMATCH",
            path=EXPORT_CONTRACT_FILENAME,
        )
    runner = load_actor_for_export(contract, config, checkpoint)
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
    "robot_runtime_from_actuators",
    "robot_runtime_from_config",
]
