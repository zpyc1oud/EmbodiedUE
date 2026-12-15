"""Policy artifact container: observation/action plans + RSL-RL ONNX bytes.

The container binds *our* plans to an RSL-RL-exported ONNX model. It does not
describe network topology, activations, weights, or observation normalization —
those live inside the ONNX graph.

Stable ``ConfigError.code`` values:

+----------------------------------+----------------------------------------------+
| code                             | meaning                                      |
+==================================+==============================================+
| ``ARTIFACT_BAD_MAGIC``           | leading 8 bytes are not ``UERLPOL\x00``      |
| ``ARTIFACT_VERSION_MISMATCH``    | ``format_version`` missing or unsupported    |
| ``ARTIFACT_JSON_TRUNCATED``      | JSON segment shorter than ``json_length``    |
| ``ARTIFACT_ONNX_LENGTH_OOB``     | ``onnx_length`` exceeds remaining bytes      |
| ``ARTIFACT_TRAILING_DATA``       | bytes remain after the ONNX segment          |
| ``ARTIFACT_NOT_MAPPING``         | JSON root or nested object is not a mapping  |
| ``ARTIFACT_MISSING_FIELD``       | required JSON field absent                   |
| ``ARTIFACT_UNKNOWN_KEY``         | unexpected JSON key                          |
| ``ARTIFACT_TYPE_MISMATCH``       | JSON value has the wrong type                |
| ``ARTIFACT_ONNX_INVALID``        | ONNX segment is not a parseable model        |
| ``ARTIFACT_OBS_WIDTH_MISMATCH``  | policy group width != ONNX input feature dim |
| ``ARTIFACT_ACTION_WIDTH_MISMATCH``| ONNX output dim != action_plan.policy_width|
| ``ARTIFACT_METADATA_INVALID``    | metadata run_hash / git_identity invalid     |
| ``ARTIFACT_TIMING_INVALID``      | timing fields are missing or invalid         |
| ``ARTIFACT_CONTROL_INTERFACE_INVALID`` | control_interface segment invalid      |
+----------------------------------+----------------------------------------------+

Binary layout (little-endian):

=======  ============================================
offset   content
=======  ============================================
0        magic ``UERLPOL\x00`` (8 bytes)
8        format_ver ``uint32``
12       json_length ``uint32``
16       json_bytes (UTF-8)
…        onnx_length ``uint64``
…        onnx_bytes
=======  ============================================
"""

from __future__ import annotations

import json
import os
import struct
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Final

from uerl.core.config.canonical import canonical_json, to_jsonable
from uerl.core.inputs import ResolvedInput
from uerl.core.inputs.serialization import input_contract, parse_input_contract
from uerl.core.mdp.plan import ActionPlan, ObservationPlan
from uerl.errors import ConfigError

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

ARTIFACT_MAGIC: Final[bytes] = b"UERLPOL\x00"
ARTIFACT_FORMAT_VERSION: Final[int] = 2

_HEADER = struct.Struct("<8sII")
_ONNX_LEN = struct.Struct("<Q")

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
        payload = self._json_payload()
        json_bytes = canonical_json(payload).encode("utf-8")
        body = bytearray()
        body.extend(_HEADER.pack(ARTIFACT_MAGIC, self.format_version, len(json_bytes)))
        body.extend(json_bytes)
        body.extend(_ONNX_LEN.pack(len(self.onnx)))
        body.extend(self.onnx)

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
        if len(data) < _HEADER.size:
            raise ConfigError(
                "artifact header is truncated",
                code="ARTIFACT_JSON_TRUNCATED",
                path="header",
            )
        magic, format_version, json_length = _HEADER.unpack_from(data, 0)
        if magic != ARTIFACT_MAGIC:
            raise ConfigError(
                f"artifact magic {magic!r} does not match {ARTIFACT_MAGIC!r}",
                code="ARTIFACT_BAD_MAGIC",
                path="magic",
            )
        if format_version != ARTIFACT_FORMAT_VERSION:
            raise ConfigError(
                f"unsupported format_version {format_version}; expected {ARTIFACT_FORMAT_VERSION}",
                code="ARTIFACT_VERSION_MISMATCH",
                path="format_version",
            )
        json_start = _HEADER.size
        json_end = json_start + json_length
        if json_length < 0 or json_end > len(data):
            raise ConfigError(
                "JSON segment is truncated",
                code="ARTIFACT_JSON_TRUNCATED",
                path="json",
            )
        if json_end + _ONNX_LEN.size > len(data):
            raise ConfigError(
                "onnx_length field is truncated",
                code="ARTIFACT_ONNX_LENGTH_OOB",
                path="onnx_length",
            )
        (onnx_length,) = _ONNX_LEN.unpack_from(data, json_end)
        onnx_start = json_end + _ONNX_LEN.size
        onnx_end = onnx_start + onnx_length
        if onnx_length < 0 or onnx_end > len(data):
            raise ConfigError(
                "onnx_length exceeds remaining bytes",
                code="ARTIFACT_ONNX_LENGTH_OOB",
                path="onnx",
            )
        if onnx_end != len(data):
            raise ConfigError(
                "artifact contains trailing data after ONNX segment",
                code="ARTIFACT_TRAILING_DATA",
                path="onnx",
            )

        try:
            raw_json = data[json_start:json_end].decode("utf-8")
            payload = json.loads(raw_json)
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ConfigError(
                f"JSON segment is truncated or invalid: {exc}",
                code="ARTIFACT_JSON_TRUNCATED",
                path="json",
            ) from exc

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
        onnx_bytes = data[onnx_start:onnx_end]
        _parse_onnx_model(onnx_bytes)

        return cls(
            format_version=format_version,
            task_id=task_id,
            robot_id=robot_id,
            observation_plan=observation_plan,
            action_plan=action_plan,
            robot_runtime=robot_runtime,
            control_interface=control_interface,
            onnx=onnx_bytes,
            metadata=metadata,
            timing=timing,
            input_requirements=requirements,
        )

    def validate(self) -> None:
        model = _parse_onnx_model(self.onnx)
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
