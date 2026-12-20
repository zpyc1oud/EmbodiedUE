"""Single-file ONNX policies with a versioned deployment contract."""

from __future__ import annotations

import json
import os
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Final

from onnx import ModelProto

from kinegen.core.config.canonical import canonical_json, to_jsonable
from kinegen.core.inputs import ResolvedInput
from kinegen.core.inputs.serialization import input_contract, parse_input_contract
from kinegen.core.mdp.plan import ActionPlan, ObservationPlan
from kinegen.errors import ConfigError

from ._validation import (
    SUPPORTED_CONTROL_UNITS as SUPPORTED_CONTROL_UNITS,
)
from ._validation import (
    _feature_dim,
    _parse_onnx_model,
    _reject_unknown_keys,
    _require_mapping,
    _require_nonempty_str,
)
from .control_interface import (
    CONTROL_COORDINATE_FRAME as CONTROL_COORDINATE_FRAME,
)
from .control_interface import (
    ControlChannelSpec as ControlChannelSpec,
)
from .control_interface import (
    ControlInterface as ControlInterface,
)
from .control_interface import (
    LocomotionMapping as LocomotionMapping,
)
from .schema import (
    ArtifactMetadata as ArtifactMetadata,
)
from .schema import (
    ArtifactTiming as ArtifactTiming,
)
from .schema import (
    RobotRuntime as RobotRuntime,
)
from .schema import (
    RobotRuntimeActuator as RobotRuntimeActuator,
)

POLICY_METADATA_KEY: Final = "kinegen.policy"
ARTIFACT_FORMAT_VERSION: Final[int] = 2


def _unique_fields(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate deployment field")
    return fields


_JSON_KEYS: Final[frozenset[str]] = frozenset(
    {
        "format_version",
        "task_id",
        "robot_id",
        "observation_plan",
        "action_plan",
        "action_columns",
        "robot_runtime",
        "control_interface",
        "timing",
        "metadata",
        "input_contract",
    }
)


def _action_columns(plan: ActionPlan, runtime: RobotRuntime) -> list[dict[str, Any]]:
    """Bind every flattened target to its joint, named output and raw policy column."""
    producers = {op.output: op for op in plan.ops}
    count = sum(producers[name].width for name in plan.command_fields)
    if count != len(runtime.actuators):
        raise ConfigError(
            f"action plan produces {count} columns for {len(runtime.actuators)} actuators",
            code="ARTIFACT_ACTION_WIDTH_MISMATCH",
            path="robot_runtime.actuators",
        )

    def source(field: str, column: int) -> int:
        op = producers[field]
        while 0 <= column < op.width:
            if op.op == "policy_action" and op.width == plan.policy_width:
                return column
            if op.op == "concat":
                for name in op.inputs:
                    part = producers[name]
                    if column < part.width:
                        op = part
                        break
                    column -= part.width
                else:
                    break
                continue
            if len(op.inputs) != 1:
                break
            if op.op == "slice":
                start = op.params.get("start")
                if type(start) is not int or start < 0 or op.params.get("width") != op.width:
                    break
                column += start
            elif op.op not in {"clip", "offset", "scale"}:
                break
            op = producers[op.inputs[0]]
        raise ConfigError(
            f"cannot trace action slice for {field!r} to a policy column",
            code="ARTIFACT_ACTION_WIDTH_MISMATCH",
            path="action_plan.ops",
        )

    columns: list[dict[str, Any]] = []
    for field in plan.command_fields:
        for offset in range(producers[field].width):
            joint = runtime.actuators[len(columns)].joint
            columns.append({"joint": joint, "field": field, "source": source(field, offset)})
    return columns


def _check_action_columns(value: object, plan: ActionPlan, runtime: RobotRuntime) -> None:
    expected = _action_columns(plan, runtime)
    if not isinstance(value, list) or len(value) != len(expected):
        raise ConfigError(
            "action_columns must bind each robot_runtime actuator",
            code="ARTIFACT_MISSING_FIELD",
            path="action_columns",
        )
    for index, (row, binding) in enumerate(zip(value, expected, strict=True)):
        key = f"action_columns[{index}]"
        column = _require_mapping(row, path=key)
        _reject_unknown_keys(column, frozenset(binding), path=key)
        for field, origin in (
            ("joint", f"robot_runtime.actuators[{index}].joint"),
            ("field", "action_plan.command_fields"),
            ("source", "action_plan.ops.slice.start"),
        ):
            actual = column.get(field)
            if type(actual) is not type(binding[field]) or actual != binding[field]:
                raise ConfigError(
                    f"{key}.{field} disagrees with {origin}",
                    code="ARTIFACT_ACTION_COLUMN_MISMATCH",
                    path=origin,
                )


@dataclass(frozen=True, slots=True)
class PolicyArtifact:
    """Immutable policy artifact: plans, timing, ONNX bytes, and metadata."""

    format_version: int
    task_id: str
    robot_id: str
    observation_plan: ObservationPlan
    action_plan: ActionPlan
    robot_runtime: RobotRuntime
    control_interface: ControlInterface
    timing: ArtifactTiming
    onnx: bytes
    metadata: ArtifactMetadata
    input_requirements: tuple[ResolvedInput, ...] = ()

    def __post_init__(self) -> None:
        if type(self.format_version) is not int or isinstance(self.format_version, bool):
            raise ConfigError(
                f"format_version must be an int, got {type(self.format_version).__name__}",
                code="ARTIFACT_VERSION_MISMATCH",
                path="format_version",
            )
        if self.format_version != ARTIFACT_FORMAT_VERSION:
            raise ConfigError(
                f"unsupported format_version {self.format_version}; expected {ARTIFACT_FORMAT_VERSION}",
                code="ARTIFACT_VERSION_MISMATCH",
                path="format_version",
            )
        if not isinstance(self.task_id, str) or not self.task_id:
            raise ConfigError(
                "task_id must be a non-empty string",
                code="ARTIFACT_TYPE_MISMATCH",
                path="task_id",
            )
        if not isinstance(self.robot_id, str) or not self.robot_id:
            raise ConfigError(
                "robot_id must be a non-empty string",
                code="ARTIFACT_TYPE_MISMATCH",
                path="robot_id",
            )
        if not isinstance(self.control_interface, ControlInterface):
            raise ConfigError(
                "control_interface must be a ControlInterface",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface",
            )
        if not isinstance(self.timing, ArtifactTiming):
            raise ConfigError(
                "timing must be an ArtifactTiming",
                code="ARTIFACT_TIMING_INVALID",
                path="timing",
            )
        if not isinstance(self.onnx, (bytes, bytearray)):
            raise ConfigError(
                "onnx must be bytes",
                code="ARTIFACT_TYPE_MISMATCH",
                path="onnx",
            )
        object.__setattr__(self, "onnx", bytes(self.onnx))
        object.__setattr__(self, "input_requirements", parse_input_contract(input_contract(self.input_requirements)))

    def write(self, path: Path) -> None:
        target = Path(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        model = _parse_onnx_model(self.onnx)
        self._validate_bindings(model)
        if any(entry.key == POLICY_METADATA_KEY for entry in model.metadata_props):
            raise ConfigError("policy metadata already present", code="ARTIFACT_METADATA_INVALID", path="onnx")
        model.metadata_props.add(key=POLICY_METADATA_KEY, value=canonical_json(self._json_payload()))
        body = model.SerializeToString()

        temporary: Path | None = None
        try:
            with tempfile.NamedTemporaryFile(
                mode="wb",
                dir=target.parent,
                prefix=f".{target.name}.",
                suffix=".tmp",
                delete=False,
            ) as stream:
                temporary = Path(stream.name)
                stream.write(body)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, target)
            temporary = None
        finally:
            if temporary is not None and temporary.exists():
                temporary.unlink()

    @classmethod
    def read(cls, path: Path) -> PolicyArtifact:
        data = Path(path).read_bytes()
        return cls.from_bytes(data)

    @classmethod
    def from_bytes(cls, data: bytes) -> PolicyArtifact:
        model = _parse_onnx_model(data)
        indices = [i for i, entry in enumerate(model.metadata_props) if entry.key == POLICY_METADATA_KEY]
        if len(indices) != 1:
            raise ConfigError(
                "expected one policy metadata entry", code="ARTIFACT_METADATA_INVALID", path=POLICY_METADATA_KEY
            )
        index = indices[0]
        try:
            payload = json.loads(model.metadata_props[index].value, object_pairs_hook=_unique_fields)
        except (ValueError, RecursionError) as exc:
            raise ConfigError(
                "invalid deployment JSON", code="ARTIFACT_METADATA_INVALID", path=POLICY_METADATA_KEY
            ) from exc
        del model.metadata_props[index]

        mapping = _require_mapping(payload, path="")
        _reject_unknown_keys(mapping, _JSON_KEYS, path="")
        if "input_contract" not in mapping:
            raise ConfigError("missing input_contract", code="ARTIFACT_MISSING_FIELD", path="input_contract")
        requirements = parse_input_contract(mapping["input_contract"])
        task_id = _require_nonempty_str(mapping.get("task_id"), path="task_id")
        robot_id = _require_nonempty_str(mapping.get("robot_id"), path="robot_id")
        if "observation_plan" not in mapping:
            raise ConfigError(
                "missing required field 'observation_plan'",
                code="ARTIFACT_MISSING_FIELD",
                path="observation_plan",
            )
        if "action_plan" not in mapping:
            raise ConfigError(
                "missing required field 'action_plan'",
                code="ARTIFACT_MISSING_FIELD",
                path="action_plan",
            )
        if "robot_runtime" not in mapping:
            raise ConfigError(
                "missing required field 'robot_runtime'",
                code="ARTIFACT_MISSING_FIELD",
                path="robot_runtime",
            )
        if "control_interface" not in mapping:
            raise ConfigError(
                "missing required field 'control_interface'",
                code="ARTIFACT_MISSING_FIELD",
                path="control_interface",
            )
        if "timing" not in mapping:
            raise ConfigError(
                "missing required field 'timing'",
                code="ARTIFACT_MISSING_FIELD",
                path="timing",
            )
        if "metadata" not in mapping:
            raise ConfigError(
                "missing required field 'metadata'",
                code="ARTIFACT_MISSING_FIELD",
                path="metadata",
            )

        observation_plan = ObservationPlan.from_json(
            _require_mapping(mapping["observation_plan"], path="observation_plan")
        )
        action_plan = ActionPlan.from_json(_require_mapping(mapping["action_plan"], path="action_plan"))
        robot_runtime = RobotRuntime.from_json(_require_mapping(mapping["robot_runtime"], path="robot_runtime"))
        _check_action_columns(mapping.get("action_columns"), action_plan, robot_runtime)
        control_interface = ControlInterface.from_json(
            _require_mapping(mapping["control_interface"], path="control_interface"),
            path="control_interface",
        )
        timing = ArtifactTiming.from_json(_require_mapping(mapping["timing"], path="timing"))
        metadata = ArtifactMetadata.from_json(_require_mapping(mapping["metadata"], path="metadata"))
        format_version = mapping.get("format_version")
        if type(format_version) is not int:
            raise ConfigError("invalid format version", code="ARTIFACT_VERSION_MISMATCH", path="format_version")
        artifact = cls(
            format_version=format_version,
            task_id=task_id,
            robot_id=robot_id,
            observation_plan=observation_plan,
            action_plan=action_plan,
            robot_runtime=robot_runtime,
            control_interface=control_interface,
            onnx=model.SerializeToString(),
            metadata=metadata,
            timing=timing,
            input_requirements=requirements,
        )

        artifact._validate_bindings(model)
        return artifact

    def validate(self) -> None:
        self._validate_bindings(_parse_onnx_model(self.onnx))

    def _validate_bindings(self, model: ModelProto) -> None:
        input_width = _feature_dim(model.graph.input, path="onnx.input")
        output_width = _feature_dim(model.graph.output, path="onnx.output")

        if "policy" not in self.observation_plan.group_widths:
            raise ConfigError(
                "observation plan is missing the 'policy' group",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="observation_plan.group_widths.policy",
            )
        extra_groups = sorted(name for name in self.observation_plan.groups if name != "policy")
        if extra_groups:
            raise ConfigError(
                f"deployable policy artifact must only contain the 'policy' observation group, got {extra_groups!r}",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="observation_plan.groups",
            )
        policy_width = self.observation_plan.group_widths["policy"]
        if policy_width != input_width:
            raise ConfigError(
                f"observation policy group width {policy_width} != ONNX input dim {input_width}",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="observation_plan.group_widths.policy",
            )
        _action_columns(self.action_plan, self.robot_runtime)
        if output_width != self.action_plan.policy_width:
            raise ConfigError(
                f"ONNX output dim {output_width} != action_plan.policy_width {self.action_plan.policy_width}",
                code="ARTIFACT_ACTION_WIDTH_MISMATCH",
                path="action_plan.policy_width",
            )

        channels_by_name = {channel.name: channel for channel in self.control_interface.channels}
        for index, op in enumerate(self.observation_plan.ops):
            if op.op != "command":
                continue
            channel_name = op.params.get("channel")
            if not isinstance(channel_name, str) or not channel_name:
                raise ConfigError(
                    "observation plan command op is missing params.channel",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"observation_plan.ops[{index}].params.channel",
                )
            channel = channels_by_name.get(channel_name)
            if channel is None:
                raise ConfigError(
                    f"observation plan command op references unknown control channel {channel_name!r}",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"observation_plan.ops[{index}].params.channel",
                )
            if op.width != channel.width:
                raise ConfigError(
                    f"observation plan command op width {op.width} != "
                    f"control channel {channel_name!r} width {channel.width}",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"observation_plan.ops[{index}].width",
                )

    def _json_payload(self) -> dict[str, Any]:
        return {
            "format_version": self.format_version,
            "task_id": self.task_id,
            "robot_id": self.robot_id,
            "observation_plan": self.observation_plan.to_json(),
            "action_plan": self.action_plan.to_json(),
            "action_columns": _action_columns(self.action_plan, self.robot_runtime),
            "robot_runtime": to_jsonable(self.robot_runtime.to_json()),
            "control_interface": to_jsonable(self.control_interface.to_json()),
            "timing": self.timing.to_json(),
            "metadata": to_jsonable(self.metadata.to_json()),
            "input_contract": input_contract(self.input_requirements),
        }
