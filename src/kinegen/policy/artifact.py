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
from .e2e_graph import (
    E2E_ACTUATOR_TARGETS_OUTPUT,
    E2E_INPUT_NAME,
    E2E_POLICY_ACTION_OUTPUT,
    FrameSlot,
    OutputColumn,
    build_frame_layout,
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


def _unique_fields(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate deployment field")
    return fields


_JSON_KEYS: Final[frozenset[str]] = frozenset(
    {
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
        "frame_layout",
        "output_layout",
    }
)


def _action_columns(plan: ActionPlan, runtime: RobotRuntime) -> list[dict[str, Any]]:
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


def _named_feature_dim(value_infos: Any, target_name: str, *, path: str) -> int:
    for info in value_infos:
        if info.name == target_name:
            return _feature_dim([info], path=f"{path}.{target_name}")
    raise ConfigError(
        f"ONNX graph missing required tensor {target_name!r}",
        code="ARTIFACT_ONNX_INVALID",
        path=path,
    )


@dataclass(frozen=True, slots=True)
class PolicyArtifact:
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
    frame_layout: tuple[FrameSlot, ...] = ()
    output_layout: tuple[OutputColumn, ...] = ()

    def __post_init__(self) -> None:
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
        object.__setattr__(self, "frame_layout", tuple(self.frame_layout))
        object.__setattr__(self, "output_layout", tuple(self.output_layout))
        if not self.frame_layout or not self.output_layout:
            raise ConfigError(
                "policy artifact requires non-empty frame_layout and output_layout",
                code="ARTIFACT_MISSING_FIELD",
                path="frame_layout",
            )
        if not isinstance(self.input_requirements, tuple) or not all(
            isinstance(item, ResolvedInput) for item in self.input_requirements
        ):
            object.__setattr__(
                self, "input_requirements", parse_input_contract(input_contract(self.input_requirements))
            )

    def to_bytes(self) -> bytes:
        model = _parse_onnx_model(self.onnx)
        self._validate_bindings(model)
        expected_json = canonical_json(self._json_payload())
        existing = [i for i, entry in enumerate(model.metadata_props) if entry.key == POLICY_METADATA_KEY]
        if len(existing) == 1 and model.metadata_props[existing[0]].value == expected_json:
            return self.onnx
        for index in reversed(existing):
            del model.metadata_props[index]
        model.metadata_props.add(key=POLICY_METADATA_KEY, value=expected_json)
        return bytes(model.SerializeToString())

    def write(self, path: Path) -> None:
        target = Path(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        body = self.to_bytes()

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

        mapping = _require_mapping(payload, path="")
        _reject_unknown_keys(mapping, _JSON_KEYS, path="")
        if "input_contract" not in mapping:
            raise ConfigError("missing input_contract", code="ARTIFACT_MISSING_FIELD", path="input_contract")
        requirements = parse_input_contract(mapping["input_contract"])
        task_id = _require_nonempty_str(mapping.get("task_id"), path="task_id")
        robot_id = _require_nonempty_str(mapping.get("robot_id"), path="robot_id")
        for field in (
            "observation_plan",
            "action_plan",
            "robot_runtime",
            "control_interface",
            "timing",
            "metadata",
        ):
            if field not in mapping:
                raise ConfigError(
                    f"missing required field '{field}'",
                    code="ARTIFACT_MISSING_FIELD",
                    path=field,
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
        raw_frame = mapping.get("frame_layout")
        if not isinstance(raw_frame, list) or not raw_frame:
            raise ConfigError("missing frame_layout", code="ARTIFACT_MISSING_FIELD", path="frame_layout")
        frame_layout = tuple(
            FrameSlot.from_json(_require_mapping(item, path=f"frame_layout[{i}]"), path=f"frame_layout[{i}]")
            for i, item in enumerate(raw_frame)
        )
        raw_out = mapping.get("output_layout")
        if not isinstance(raw_out, list) or not raw_out:
            raise ConfigError("missing output_layout", code="ARTIFACT_MISSING_FIELD", path="output_layout")
        output_layout = tuple(
            OutputColumn.from_json(_require_mapping(item, path=f"output_layout[{i}]"), path=f"output_layout[{i}]")
            for i, item in enumerate(raw_out)
        )

        artifact = cls(
            task_id=task_id,
            robot_id=robot_id,
            observation_plan=observation_plan,
            action_plan=action_plan,
            robot_runtime=robot_runtime,
            control_interface=control_interface,
            onnx=bytes(data),
            metadata=metadata,
            timing=timing,
            input_requirements=requirements,
            frame_layout=frame_layout,
            output_layout=output_layout,
        )

        artifact._validate_bindings(model)
        return artifact

    def validate(self) -> None:
        self._validate_bindings(_parse_onnx_model(self.onnx))

    def _validate_e2e_bindings(self, model: ModelProto) -> None:
        if len(model.graph.input) != 1 or model.graph.input[0].name != E2E_INPUT_NAME:
            raise ConfigError(
                f"ONNX must have a single input named {E2E_INPUT_NAME!r}",
                code="ARTIFACT_ONNX_INVALID",
                path="onnx.input",
            )
        frame_width = _feature_dim(model.graph.input, path="onnx.input")
        if len(model.graph.output) != 2:
            raise ConfigError(
                f"ONNX must have 2 named outputs ({E2E_POLICY_ACTION_OUTPUT!r}, {E2E_ACTUATOR_TARGETS_OUTPUT!r}), "
                f"got {len(model.graph.output)}",
                code="ARTIFACT_ONNX_INVALID",
                path="onnx.output",
            )
        policy_out_width = _named_feature_dim(model.graph.output, E2E_POLICY_ACTION_OUTPUT, path="onnx.output")
        targets_out_width = _named_feature_dim(model.graph.output, E2E_ACTUATOR_TARGETS_OUTPUT, path="onnx.output")

        expected_offset = 0
        seen_names: set[str] = set()
        channels_by_name = {channel.name: channel for channel in self.control_interface.channels}
        state_fields: list[str] = []
        for idx, slot in enumerate(self.frame_layout):
            if slot.name in seen_names:
                raise ConfigError(
                    f"duplicate frame_layout slot {slot.name!r}",
                    code="ARTIFACT_OBS_WIDTH_MISMATCH",
                    path=f"frame_layout[{idx}]",
                )
            seen_names.add(slot.name)
            if slot.offset != expected_offset:
                raise ConfigError(
                    f"frame_layout[{idx}] offset {slot.offset} != expected contiguous offset {expected_offset}",
                    code="ARTIFACT_OBS_WIDTH_MISMATCH",
                    path=f"frame_layout[{idx}].offset",
                )
            expected_offset += slot.width
            if slot.kind == "state":
                state_fields.append(slot.source)
            elif slot.kind == "command":
                channel = channels_by_name.get(slot.source)
                if channel is None or channel.width != slot.width:
                    raise ConfigError(
                        f"frame_layout[{idx}] command slot {slot.source!r} disagrees with control_interface",
                        code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                        path=f"frame_layout[{idx}]",
                    )
            elif slot.kind == "previous_action" and slot.width != self.action_plan.policy_width:
                raise ConfigError(
                    f"frame_layout[{idx}] previous_action width {slot.width} != "
                    f"policy_width {self.action_plan.policy_width}",
                    code="ARTIFACT_ACTION_WIDTH_MISMATCH",
                    path=f"frame_layout[{idx}]",
                )

        if expected_offset != frame_width:
            raise ConfigError(
                f"frame_layout total width {expected_offset} != ONNX frame input width {frame_width}",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="frame_layout",
            )
        if tuple(state_fields) != self.observation_plan.state_requirements:
            raise ConfigError(
                "frame_layout state fields must match observation_plan.state_requirements in order",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="frame_layout",
            )
        channel_units = {channel.name: channel.units for channel in self.control_interface.channels}
        expected_frame_layout = build_frame_layout(self.observation_plan, self.action_plan, channel_units)
        if self.frame_layout != expected_frame_layout:
            raise ConfigError(
                "frame_layout disagrees with observation_plan, action_plan, or control_interface",
                code="ARTIFACT_OBS_WIDTH_MISMATCH",
                path="frame_layout",
            )
        if policy_out_width != self.action_plan.policy_width:
            raise ConfigError(
                f"ONNX {E2E_POLICY_ACTION_OUTPUT} width {policy_out_width} != "
                f"policy_width {self.action_plan.policy_width}",
                code="ARTIFACT_ACTION_WIDTH_MISMATCH",
                path="action_plan.policy_width",
            )
        if targets_out_width != len(self.robot_runtime.actuators):
            raise ConfigError(
                f"ONNX {E2E_ACTUATOR_TARGETS_OUTPUT} width {targets_out_width} != "
                f"actuator count {len(self.robot_runtime.actuators)}",
                code="ARTIFACT_ACTION_WIDTH_MISMATCH",
                path="robot_runtime.actuators",
            )
        if len(self.output_layout) != len(self.robot_runtime.actuators):
            raise ConfigError(
                f"output_layout length {len(self.output_layout)} != actuator count {len(self.robot_runtime.actuators)}",
                code="ARTIFACT_ACTION_COLUMN_MISMATCH",
                path="output_layout",
            )
        expected_cols = _action_columns(self.action_plan, self.robot_runtime)
        for idx, (col, act, exp) in enumerate(
            zip(self.output_layout, self.robot_runtime.actuators, expected_cols, strict=True)
        ):
            if (
                col.index != idx
                or col.joint != act.joint
                or col.target_mode != act.target_mode
                or col.unit != act.unit
                or col.field != exp["field"]
                or col.source != exp["source"]
            ):
                raise ConfigError(
                    f"output_layout[{idx}] disagrees with robot_runtime.actuators[{idx}]",
                    code="ARTIFACT_ACTION_COLUMN_MISMATCH",
                    path=f"output_layout[{idx}]",
                )

    def _validate_bindings(self, model: ModelProto) -> None:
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
        _action_columns(self.action_plan, self.robot_runtime)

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

        self._validate_e2e_bindings(model)

    def _json_payload(self) -> dict[str, Any]:
        return {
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
            "frame_layout": [slot.to_json() for slot in self.frame_layout],
            "output_layout": [col.to_json() for col in self.output_layout],
        }
