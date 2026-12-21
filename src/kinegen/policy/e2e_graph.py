from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any, Final, Literal

import numpy as np
import onnx
from onnx import ModelProto, NodeProto, TensorProto, helper, numpy_helper

from kinegen.core.mdp.plan import ActionPlan, ObservationPlan, PlanOp
from kinegen.errors import ConfigError

if TYPE_CHECKING:
    from kinegen.core.inputs.contract import ResolvedInput
    from kinegen.policy.artifact import (
        ArtifactMetadata,
        ArtifactTiming,
        ControlInterface,
        PolicyArtifact,
        RobotRuntime,
    )

E2E_INPUT_NAME: Final[str] = "frame"
E2E_POLICY_ACTION_OUTPUT: Final[str] = "policy_action"
E2E_ACTUATOR_TARGETS_OUTPUT: Final[str] = "actuator_targets"

FrameSlotKind = Literal["state", "command", "previous_action", "control_frame_dt", "phase_clock"]
_VALID_SLOT_KINDS: Final[frozenset[str]] = frozenset(
    {"state", "command", "previous_action", "control_frame_dt", "phase_clock"}
)


def _as_float_param(value: object, *, path: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ConfigError(f"{path} must be numeric", code="ARTIFACT_TYPE_MISMATCH", path=path)
    return float(value)


def _as_int_param(value: object, *, path: str) -> int:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ConfigError(f"{path} must be integer", code="ARTIFACT_TYPE_MISMATCH", path=path)
    return int(value)


def _as_slot_kind(value: str, *, path: str) -> FrameSlotKind:
    if value == "state":
        return "state"
    if value == "command":
        return "command"
    if value == "previous_action":
        return "previous_action"
    if value == "control_frame_dt":
        return "control_frame_dt"
    if value == "phase_clock":
        return "phase_clock"
    raise ConfigError(f"{path}.kind invalid: {value!r}", code="ARTIFACT_TYPE_MISMATCH", path=path)


@dataclass(frozen=True, slots=True)
class FrameSlot:
    name: str
    kind: FrameSlotKind
    offset: int
    width: int
    source: str
    unit: str
    frequency_hz: float | None = None

    def to_json(self) -> dict[str, Any]:
        payload: dict[str, Any] = {
            "name": self.name,
            "kind": self.kind,
            "offset": self.offset,
            "width": self.width,
            "source": self.source,
            "unit": self.unit,
        }
        if self.frequency_hz is not None:
            payload["frequency_hz"] = self.frequency_hz
        return payload

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str) -> FrameSlot:
        allowed = frozenset({"name", "kind", "offset", "width", "source", "unit", "frequency_hz"})
        unknown = sorted(set(payload.keys()) - allowed)
        if unknown:
            raise ConfigError(f"{path} contains unknown keys {unknown!r}", code="ARTIFACT_UNKNOWN_KEY", path=path)
        name = payload.get("name")
        kind = payload.get("kind")
        offset = payload.get("offset")
        width = payload.get("width")
        source = payload.get("source")
        unit = payload.get("unit")
        freq_raw = payload.get("frequency_hz")

        if not isinstance(name, str) or not name:
            raise ConfigError(f"{path}.name must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(kind, str) or kind not in _VALID_SLOT_KINDS:
            raise ConfigError(f"{path}.kind invalid: {kind!r}", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if type(offset) is not int or offset < 0:
            raise ConfigError(f"{path}.offset must be a non-negative int", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if type(width) is not int or width <= 0:
            raise ConfigError(f"{path}.width must be a positive int", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(source, str) or not source:
            raise ConfigError(f"{path}.source must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(unit, str) or not unit:
            raise ConfigError(f"{path}.unit must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)

        freq: float | None = None
        if kind == "phase_clock":
            if not isinstance(freq_raw, (int, float)) or isinstance(freq_raw, bool):
                raise ConfigError(
                    f"{path}.frequency_hz is required for phase_clock", code="ARTIFACT_MISSING_FIELD", path=path
                )
            freq = float(freq_raw)
            if not math.isfinite(freq) or freq <= 0.0:
                raise ConfigError(
                    f"{path}.frequency_hz must be finite and positive", code="ARTIFACT_TYPE_MISMATCH", path=path
                )
            if width != 2:
                raise ConfigError(
                    f"{path}.width must be 2 for phase_clock", code="ARTIFACT_OBS_WIDTH_MISMATCH", path=path
                )
        elif freq_raw is not None:
            raise ConfigError(
                f"{path}.frequency_hz is only valid for phase_clock", code="ARTIFACT_TYPE_MISMATCH", path=path
            )
        if kind == "control_frame_dt" and width != 1:
            raise ConfigError(
                f"{path}.width must be 1 for control_frame_dt", code="ARTIFACT_OBS_WIDTH_MISMATCH", path=path
            )
        return cls(
            name=name,
            kind=_as_slot_kind(kind, path=path),
            offset=offset,
            width=width,
            source=source,
            unit=unit,
            frequency_hz=freq,
        )


@dataclass(frozen=True, slots=True)
class OutputColumn:
    index: int
    joint: str
    field: str
    target_mode: str
    unit: str
    source: int

    def to_json(self) -> dict[str, Any]:
        return {
            "index": self.index,
            "joint": self.joint,
            "field": self.field,
            "target_mode": self.target_mode,
            "unit": self.unit,
            "source": self.source,
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str) -> OutputColumn:
        allowed = frozenset({"index", "joint", "field", "target_mode", "unit", "source"})
        unknown = sorted(set(payload.keys()) - allowed)
        if unknown:
            raise ConfigError(f"{path} contains unknown keys {unknown!r}", code="ARTIFACT_UNKNOWN_KEY", path=path)
        index = payload.get("index")
        joint = payload.get("joint")
        field = payload.get("field")
        target_mode = payload.get("target_mode")
        unit = payload.get("unit")
        source = payload.get("source")
        if type(index) is not int or index < 0:
            raise ConfigError(f"{path}.index must be a non-negative int", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(joint, str) or not joint:
            raise ConfigError(f"{path}.joint must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(field, str) or not field:
            raise ConfigError(f"{path}.field must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if not isinstance(target_mode, str) or not target_mode:
            raise ConfigError(
                f"{path}.target_mode must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path
            )
        if not isinstance(unit, str) or not unit:
            raise ConfigError(f"{path}.unit must be a non-empty string", code="ARTIFACT_TYPE_MISMATCH", path=path)
        if type(source) is not int or source < 0:
            raise ConfigError(f"{path}.source must be a non-negative int", code="ARTIFACT_TYPE_MISMATCH", path=path)
        return cls(index=index, joint=joint, field=field, target_mode=target_mode, unit=unit, source=source)


def _infer_state_unit(field: str) -> str:
    if field.endswith(".body_pose"):
        return "m_and_unit_quat_xyzw"
    if field.endswith(".body_linear_velocity"):
        return "m/s"
    if field.endswith(".body_angular_velocity"):
        return "rad/s"
    if field.endswith(".joint_position"):
        return "rad"
    if field.endswith(".joint_velocity"):
        return "rad/s"
    if field.endswith((".terrain_height", ".ground_clearance")):
        return "m"
    if field.endswith(".contact_force"):
        return "N"
    if field.endswith(".contact"):
        return "bool_01"
    return "si"


def build_frame_layout(
    obs_plan: ObservationPlan,
    action_plan: ActionPlan,
    channel_units: Mapping[str, tuple[str, ...]],
) -> tuple[FrameSlot, ...]:
    select_widths: dict[str, int] = {}
    for op in obs_plan.ops:
        if op.op == "select":
            field = str(op.params["field"])
            select_widths[field] = int(op.width)

    slots: list[FrameSlot] = []
    offset = 0

    for field in obs_plan.state_requirements:
        if field not in select_widths:
            continue
        width = select_widths[field]
        slots.append(
            FrameSlot(
                name=field,
                kind="state",
                offset=offset,
                width=width,
                source=field,
                unit=_infer_state_unit(field),
            )
        )
        offset += width

    seen_commands: set[str] = set()
    for op in obs_plan.ops:
        if op.op != "command":
            continue
        channel = str(op.params["channel"])
        if channel in seen_commands:
            continue
        seen_commands.add(channel)
        units = channel_units.get(channel, ())
        unit = ",".join(units) if units else "si"
        slots.append(
            FrameSlot(
                name=f"command:{channel}",
                kind="command",
                offset=offset,
                width=int(op.width),
                source=channel,
                unit=unit,
            )
        )
        offset += int(op.width)

    uses_prev_action = any(op.op == "previous_action" for op in (*obs_plan.ops, *action_plan.ops))
    if uses_prev_action:
        width = int(action_plan.policy_width)
        slots.append(
            FrameSlot(
                name="previous_action",
                kind="previous_action",
                offset=offset,
                width=width,
                source="previous_action",
                unit="policy_action",
            )
        )
        offset += width

    uses_dt = any(op.op == "control_frame_dt" for op in obs_plan.ops)
    if uses_dt:
        slots.append(
            FrameSlot(
                name="control_frame_dt",
                kind="control_frame_dt",
                offset=offset,
                width=1,
                source="observation_dt_s",
                unit="s",
            )
        )
        offset += 1

    seen_freqs: list[float] = []
    for op in obs_plan.ops:
        if op.op != "phase_clock":
            continue
        freq = _as_float_param(op.params["frequency_hz"], path=f"{op.output}.frequency_hz")
        if freq not in seen_freqs:
            seen_freqs.append(freq)
            slots.append(
                FrameSlot(
                    name=f"phase_clock:{len(seen_freqs) - 1}",
                    kind="phase_clock",
                    offset=offset,
                    width=2,
                    source="episode_elapsed_s",
                    unit="sin_cos",
                    frequency_hz=freq,
                )
            )
            offset += 2

    return tuple(slots)


class _OnnxBuilder:
    def __init__(self, prefix: str) -> None:
        self._prefix = prefix
        self._counter = 0
        self.nodes: list[NodeProto] = []
        self.initializers: list[TensorProto] = []

    def _name(self, tag: str) -> str:
        idx = self._counter
        self._counter += 1
        return f"{self._prefix}{tag}_{idx}"

    def const_f32(self, values: np.ndarray, tag: str) -> str:
        name = self._name(tag)
        self.initializers.append(numpy_helper.from_array(np.asarray(values, dtype=np.float32), name=name))
        return name

    def const_i64(self, values: list[int], tag: str) -> str:
        name = self._name(tag)
        self.initializers.append(numpy_helper.from_array(np.asarray(values, dtype=np.int64), name=name))
        return name

    def slice_cols(self, tensor: str, start: int, width: int, *, out_name: str | None = None) -> str:
        starts = self.const_i64([start], "slice_start")
        ends = self.const_i64([start + width], "slice_end")
        axes = self.const_i64([1], "slice_axis")
        out = out_name or self._name("slice")
        self.nodes.append(helper.make_node("Slice", [tensor, starts, ends, axes], [out], name=self._name("n_slice")))
        return out

    def concat_cols(self, tensors: list[str], *, out_name: str | None = None) -> str:
        if len(tensors) == 1 and out_name is None:
            return tensors[0]
        out = out_name or self._name("concat")
        if len(tensors) == 1:
            self.nodes.append(helper.make_node("Identity", tensors, [out], name=self._name("n_id")))
            return out
        self.nodes.append(helper.make_node("Concat", tensors, [out], axis=1, name=self._name("n_concat")))
        return out

    def binary(self, op_type: str, lhs: str, rhs: str, *, out_name: str | None = None) -> str:
        out = out_name or self._name(op_type.lower())
        self.nodes.append(helper.make_node(op_type, [lhs, rhs], [out], name=self._name(f"n_{op_type.lower()}")))
        return out

    def clip(self, tensor: str, low: float, high: float, *, out_name: str | None = None) -> str:
        low_c = self.const_f32(np.asarray(low, dtype=np.float32), "clip_min")
        high_c = self.const_f32(np.asarray(high, dtype=np.float32), "clip_max")
        out = out_name or self._name("clip")
        self.nodes.append(helper.make_node("Clip", [tensor, low_c, high_c], [out], name=self._name("n_clip")))
        return out

    def quat_rotate_inverse(self, quat_xyzw: str, vec: str, *, out_name: str | None = None) -> str:
        qx = self.slice_cols(quat_xyzw, 0, 1)
        qy = self.slice_cols(quat_xyzw, 1, 1)
        qz = self.slice_cols(quat_xyzw, 2, 1)
        qw = self.slice_cols(quat_xyzw, 3, 1)
        xyz = self.slice_cols(quat_xyzw, 0, 3)

        vx = self.slice_cols(vec, 0, 1)
        vy = self.slice_cols(vec, 1, 1)
        vz = self.slice_cols(vec, 2, 1)

        cx = self.binary("Sub", self.binary("Mul", qy, vz), self.binary("Mul", qz, vy))
        cy = self.binary("Sub", self.binary("Mul", qz, vx), self.binary("Mul", qx, vz))
        cz = self.binary("Sub", self.binary("Mul", qx, vy), self.binary("Mul", qy, vx))
        cross = self.concat_cols([cx, cy, cz])

        two = self.const_f32(np.asarray([2.0], dtype=np.float32), "two")
        one = self.const_f32(np.asarray([1.0], dtype=np.float32), "one")

        w2 = self.binary("Mul", qw, qw)
        term1_coeff = self.binary("Sub", self.binary("Mul", two, w2), one)
        term1 = self.binary("Mul", vec, term1_coeff)

        two_w = self.binary("Mul", two, qw)
        term2 = self.binary("Mul", two_w, cross)

        dot_prod = self.binary("Mul", xyz, vec)
        reduce_axes = self.const_i64([1], "sum_axis")
        dot_sum = self._name("dot")
        self.nodes.append(
            helper.make_node("ReduceSum", [dot_prod, reduce_axes], [dot_sum], keepdims=1, name=self._name("n_rsum"))
        )
        term3 = self.binary("Mul", self.binary("Mul", two, xyz), dot_sum)

        diff = self.binary("Sub", term1, term2)
        return self.binary("Add", diff, term3, out_name=out_name)


def _param_const(builder: _OnnxBuilder, value: Any, width: int, tag: str) -> str:
    if isinstance(value, tuple):
        arr = np.asarray([float(v) for v in value], dtype=np.float32).reshape(1, width)
    else:
        arr = np.asarray([float(value)], dtype=np.float32)
    return builder.const_f32(arr, tag)


def _lower_plan_ops(
    builder: _OnnxBuilder,
    ops: tuple[PlanOp, ...],
    *,
    frame_tensor: str,
    frame_slots: tuple[FrameSlot, ...],
    policy_action_tensor: str | None = None,
) -> dict[str, str]:
    state_by_source = {slot.source: slot for slot in frame_slots if slot.kind == "state"}
    cmd_by_source = {slot.source: slot for slot in frame_slots if slot.kind == "command"}
    prev_slot = next((slot for slot in frame_slots if slot.kind == "previous_action"), None)
    dt_slot = next((slot for slot in frame_slots if slot.kind == "control_frame_dt"), None)
    phase_by_freq = {slot.frequency_hz: slot for slot in frame_slots if slot.kind == "phase_clock"}

    tensors: dict[str, str] = {}
    for op in ops:
        if op.op == "select":
            slot = state_by_source[str(op.params["field"])]
            tensors[op.output] = builder.slice_cols(frame_tensor, slot.offset, slot.width)
        elif op.op == "command":
            slot = cmd_by_source[str(op.params["channel"])]
            tensors[op.output] = builder.slice_cols(frame_tensor, slot.offset, slot.width)
        elif op.op == "previous_action":
            assert prev_slot is not None
            tensors[op.output] = builder.slice_cols(frame_tensor, prev_slot.offset, prev_slot.width)
        elif op.op == "control_frame_dt":
            assert dt_slot is not None
            raw_dt = builder.slice_cols(frame_tensor, dt_slot.offset, 1)
            scale = _as_float_param(op.params["scale"], path=f"{op.output}.scale")
            if scale == 1.0:
                tensors[op.output] = raw_dt
            else:
                tensors[op.output] = builder.binary(
                    "Mul", raw_dt, builder.const_f32(np.asarray([scale], dtype=np.float32), "dt_scale")
                )
        elif op.op == "phase_clock":
            freq = _as_float_param(op.params["frequency_hz"], path=f"{op.output}.frequency_hz")
            slot = phase_by_freq[freq]
            tensors[op.output] = builder.slice_cols(frame_tensor, slot.offset, 2)
        elif op.op == "policy_action":
            assert policy_action_tensor is not None
            tensors[op.output] = policy_action_tensor
        elif op.op == "concat":
            tensors[op.output] = builder.concat_cols([tensors[name] for name in op.inputs])
        elif op.op == "slice":
            start = _as_int_param(op.params["start"], path=f"{op.output}.start")
            width = _as_int_param(op.params["width"], path=f"{op.output}.width")
            tensors[op.output] = builder.slice_cols(tensors[op.inputs[0]], start, width)
        elif op.op == "joint_pos_rel":
            default_c = _param_const(builder, op.params["default"], op.width, "jpos_default")
            tensors[op.output] = builder.binary("Sub", tensors[op.inputs[0]], default_c)
        elif op.op == "scale":
            factor_c = _param_const(builder, op.params["factor"], op.width, "scale_factor")
            tensors[op.output] = builder.binary("Mul", tensors[op.inputs[0]], factor_c)
        elif op.op == "offset":
            bias_c = _param_const(builder, op.params["bias"], op.width, "offset_bias")
            tensors[op.output] = builder.binary("Add", tensors[op.inputs[0]], bias_c)
        elif op.op == "clip":
            low = _as_float_param(op.params["low"], path=f"{op.output}.low")
            high = _as_float_param(op.params["high"], path=f"{op.output}.high")
            tensors[op.output] = builder.clip(tensors[op.inputs[0]], low, high)
        elif op.op == "rotate_inverse":
            tensors[op.output] = builder.quat_rotate_inverse(tensors[op.inputs[0]], tensors[op.inputs[1]])
        elif op.op == "projected_gravity":
            gravity = op.params["gravity"]
            assert isinstance(gravity, tuple) and len(gravity) == 3
            g_const = builder.const_f32(
                np.asarray([[float(gravity[0]), float(gravity[1]), float(gravity[2])]], dtype=np.float32),
                "gravity",
            )
            tensors[op.output] = builder.quat_rotate_inverse(tensors[op.inputs[0]], g_const)
        else:
            raise ConfigError(
                f"unsupported operator {op.op!r} in end-to-end ONNX lowering",
                code="EXPORT_UNSUPPORTED_OPERATOR",
                path=op.output,
            )
    return tensors


def _inline_actor_graph(
    actor_model: ModelProto,
    *,
    obs_tensor: str,
    policy_action_output: str,
) -> tuple[list[NodeProto], list[TensorProto]]:
    prefix = "actor/"
    actor_in = actor_model.graph.input[0].name
    actor_out = actor_model.graph.output[0].name

    def remap(name: str) -> str:
        if not name:
            return ""
        if name == actor_in:
            return obs_tensor
        if name == actor_out:
            return policy_action_output
        return f"{prefix}{name}"

    initializers: list[TensorProto] = []
    for init in actor_model.graph.initializer:
        cloned = TensorProto()
        cloned.CopyFrom(init)
        cloned.name = remap(init.name)
        initializers.append(cloned)

    nodes: list[NodeProto] = []
    for idx, node in enumerate(actor_model.graph.node):
        cloned_node = NodeProto()
        cloned_node.CopyFrom(node)
        cloned_node.name = f"{prefix}{node.name or f'node_{idx}'}"
        cloned_node.input[:] = [remap(inp) for inp in node.input]
        cloned_node.output[:] = [remap(out) for out in node.output]
        nodes.append(cloned_node)

    return nodes, initializers


def compile_e2e_onnx_bytes(
    *,
    actor_onnx: bytes,
    observation_plan: ObservationPlan,
    action_plan: ActionPlan,
    frame_layout: tuple[FrameSlot, ...],
    actuator_count: int,
) -> bytes:
    actor_model = onnx.load_from_string(actor_onnx)
    if len(actor_model.graph.input) != 1 or len(actor_model.graph.output) != 1:
        raise ConfigError(
            "end-to-end compiler requires a single-input single-output actor ONNX model",
            code="EXPORT_UNSUPPORTED_RECURRENT_MODEL",
            path="onnx",
        )
    actor_in_dims = actor_model.graph.input[0].type.tensor_type.shape.dim
    actor_out_dims = actor_model.graph.output[0].type.tensor_type.shape.dim
    expected_obs = observation_plan.group_widths.get("policy")
    if expected_obs is not None and actor_in_dims and actor_in_dims[-1].dim_value not in (0, expected_obs):
        raise ConfigError(
            f"actor ONNX input width {actor_in_dims[-1].dim_value} != policy observation width {expected_obs}",
            code="ARTIFACT_OBS_WIDTH_MISMATCH",
            path="onnx",
        )
    if actor_out_dims and actor_out_dims[-1].dim_value not in (0, action_plan.policy_width):
        raise ConfigError(
            f"actor ONNX output width {actor_out_dims[-1].dim_value} != action policy_width {action_plan.policy_width}",
            code="ARTIFACT_ACTION_WIDTH_MISMATCH",
            path="onnx",
        )

    total_frame_width = sum(slot.width for slot in frame_layout)
    obs_builder = _OnnxBuilder("obs/")
    obs_tensors = _lower_plan_ops(
        obs_builder,
        observation_plan.ops,
        frame_tensor=E2E_INPUT_NAME,
        frame_slots=frame_layout,
    )
    policy_members = [obs_tensors[name] for name in observation_plan.groups["policy"]]
    obs_vec = obs_builder.concat_cols(policy_members, out_name="obs/policy_input")

    actor_nodes, actor_inits = _inline_actor_graph(
        actor_model,
        obs_tensor=obs_vec,
        policy_action_output=E2E_POLICY_ACTION_OUTPUT,
    )

    act_builder = _OnnxBuilder("act/")
    act_tensors = _lower_plan_ops(
        act_builder,
        action_plan.ops,
        frame_tensor=E2E_INPUT_NAME,
        frame_slots=frame_layout,
        policy_action_tensor=E2E_POLICY_ACTION_OUTPUT,
    )
    cmd_members = [act_tensors[name] for name in action_plan.command_fields]
    act_builder.concat_cols(cmd_members, out_name=E2E_ACTUATOR_TARGETS_OUTPUT)

    frame_vi = helper.make_tensor_value_info(E2E_INPUT_NAME, TensorProto.FLOAT, [1, total_frame_width])
    policy_vi = helper.make_tensor_value_info(
        E2E_POLICY_ACTION_OUTPUT, TensorProto.FLOAT, [1, action_plan.policy_width]
    )
    targets_vi = helper.make_tensor_value_info(E2E_ACTUATOR_TARGETS_OUTPUT, TensorProto.FLOAT, [1, actuator_count])

    graph = helper.make_graph(
        [*obs_builder.nodes, *actor_nodes, *act_builder.nodes],
        name="kinegen_e2e_policy",
        inputs=[frame_vi],
        outputs=[policy_vi, targets_vi],
        initializer=[*obs_builder.initializers, *actor_inits, *act_builder.initializers],
    )

    actor_opset = 17
    for imp in actor_model.opset_import:
        if imp.domain in ("", "ai.onnx"):
            actor_opset = max(actor_opset, int(imp.version))
    model = helper.make_model(
        graph,
        opset_imports=[helper.make_opsetid("", actor_opset)],
        ir_version=min(int(actor_model.ir_version) or 9, 9),
    )
    onnx.checker.check_model(model)
    return bytes(model.SerializeToString())


def build_output_layout(action_plan: ActionPlan, robot_runtime: RobotRuntime) -> tuple[OutputColumn, ...]:
    from kinegen.policy.artifact import _action_columns

    raw_cols = _action_columns(action_plan, robot_runtime)
    return tuple(
        OutputColumn(
            index=idx,
            joint=act.joint,
            field=str(raw_cols[idx]["field"]),
            target_mode=act.target_mode,
            unit=act.unit,
            source=int(raw_cols[idx]["source"]),
        )
        for idx, act in enumerate(robot_runtime.actuators)
    )


def build_e2e_artifact(
    *,
    task_id: str,
    robot_id: str,
    observation_plan: ObservationPlan,
    action_plan: ActionPlan,
    robot_runtime: RobotRuntime,
    control_interface: ControlInterface,
    timing: ArtifactTiming,
    actor_onnx: bytes,
    metadata: ArtifactMetadata,
    input_requirements: tuple[ResolvedInput, ...] = (),
) -> PolicyArtifact:
    from kinegen.policy.artifact import PolicyArtifact as PolicyArtifactCls

    channel_units = {ch.name: ch.units for ch in control_interface.channels}
    frame_layout = build_frame_layout(observation_plan, action_plan, channel_units)
    output_layout = build_output_layout(action_plan, robot_runtime)
    e2e_onnx = compile_e2e_onnx_bytes(
        actor_onnx=actor_onnx,
        observation_plan=observation_plan,
        action_plan=action_plan,
        frame_layout=frame_layout,
        actuator_count=len(robot_runtime.actuators),
    )
    artifact = PolicyArtifactCls(
        task_id=task_id,
        robot_id=robot_id,
        observation_plan=observation_plan,
        action_plan=action_plan,
        robot_runtime=robot_runtime,
        control_interface=control_interface,
        timing=timing,
        onnx=e2e_onnx,
        metadata=metadata,
        input_requirements=input_requirements,
        frame_layout=frame_layout,
        output_layout=output_layout,
    )
    embedded = artifact.to_bytes()
    return PolicyArtifactCls(
        task_id=task_id,
        robot_id=robot_id,
        observation_plan=observation_plan,
        action_plan=action_plan,
        robot_runtime=robot_runtime,
        control_interface=control_interface,
        timing=timing,
        onnx=embedded,
        metadata=metadata,
        input_requirements=input_requirements,
        frame_layout=frame_layout,
        output_layout=output_layout,
    )
