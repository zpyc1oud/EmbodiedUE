"""Static v1 deployment data. No graph execution, training, or artifact I/O.

These are pre-export bindings, not a new reader for the legacy policy container.
A tensor's name determines its role, never its ordinal position in an ONNX graph.
"""

from __future__ import annotations

from dataclasses import dataclass

from uerl.core.inputs import ResolvedInput
from uerl.errors import ConfigError

from .control_interface import ControlInterface
from .schema import RobotRuntimeActuator

_PORTS = {
    "raw_frame": "physical_frame",
    "prev_action": "previous_policy_action",
    "policy_action": "raw_policy_action",
    "actuator_targets": "actuator_target",
}
_MAX_WIDTH = 2**31 - 1
_MAX_FLOAT = float.fromhex("0x1.fffffep127")


def _invalid(path: str, reason: str) -> ConfigError:
    return ConfigError(f"{path}: {reason}", path=path, code="POLICY_IO_INVALID")


def _name(value: str, path: str) -> None:
    if not isinstance(value, str) or not value or value.strip() != value or "\0" in value or value.casefold() == "none":
        raise _invalid(path, "expected a nonempty native name")


def _number(value: float, path: str) -> None:
    # Range check before conversion also rejects huge integers without OverflowError.
    if type(value) not in (int, float) or not -_MAX_FLOAT <= value <= _MAX_FLOAT:
        raise _invalid(path, "expected a finite float32 value")
    # Half the minimum subnormal is a tie that rounds to zero in float32.
    if 0 < abs(value) <= 2**-150:
        raise _invalid(path, "nonzero value would underflow to float32 zero")


def _index(value: int, path: str, *, minimum: int = 0) -> None:
    if type(value) is not int or not minimum <= value <= _MAX_WIDTH:
        raise _invalid(path, f"expected an int32 >= {minimum}")


def _unique(names: tuple[str, ...], path: str) -> None:
    for name in names:
        _name(name, path)
    if len({name.casefold() for name in names}) != len(names):
        raise _invalid(path, "duplicate or case-colliding names")


@dataclass(frozen=True, slots=True)
class TensorPortSpec:
    name: str
    shape: tuple[int, int]
    semantic: str
    dtype: str = "float32"

    def __post_init__(self) -> None:
        _name(self.name, "port.name")
        if self.name not in _PORTS or self.semantic != _PORTS[self.name]:
            raise _invalid(self.name, "unknown port name or semantic")
        if (
            type(self.dtype) is not str
            or self.dtype != "float32"
            or not isinstance(self.shape, (list, tuple))
            or len(self.shape) != 2
        ):
            raise _invalid(self.name, "expected float32[1,width]")
        batch, width = self.shape
        if type(batch) is not int or batch != 1:
            raise _invalid(self.name, "expected static batch 1")
        _index(width, f"{self.name}.width", minimum=1)
        object.__setattr__(self, "shape", (batch, width))


@dataclass(frozen=True, slots=True)
class RawFieldSpec:
    """Copy width consecutive SI values from component into raw_frame at offset."""

    offset: int
    width: int
    source: str
    source_key: str
    component: int
    unit: str
    frame: str
    missing_data: str = "fault"

    def __post_init__(self) -> None:
        _name(self.source_key, "raw_fields.source_key")
        _name(self.frame, f"{self.source_key}.frame")
        _name(self.unit, f"{self.source_key}.unit")
        _index(self.offset, f"{self.source_key}.offset")
        _index(self.width, f"{self.source_key}.width", minimum=1)
        _index(self.component, f"{self.source_key}.component")
        if max(self.component, self.offset) + self.width > _MAX_WIDTH:
            raise _invalid(self.source_key, "range exceeds int32")
        if self.source not in ("provider", "command", "clock"):
            raise _invalid(self.source_key, "unknown source")
        if self.missing_data != "fault" and not (self.source == "command" and self.missing_data == "channel_default"):
            raise _invalid(self.source_key, "only commands may opt into channel defaults")


@dataclass(frozen=True, slots=True)
class StateBindingSpec:
    output: str
    input: str
    init: str

    def __post_init__(self) -> None:
        if (self.output, self.input, self.init) != ("policy_action", "prev_action", "zeros"):
            raise _invalid("state_bindings", "v1 only supports policy_action -> prev_action initialized to zeros")


@dataclass(frozen=True, slots=True)
class PolicyIOContract:
    inputs: tuple[TensorPortSpec, ...]
    outputs: tuple[TensorPortSpec, ...]
    raw_fields: tuple[RawFieldSpec, ...]
    state_bindings: tuple[StateBindingSpec, ...] = ()

    def __post_init__(self) -> None:
        for name, cls in (
            ("inputs", TensorPortSpec),
            ("outputs", TensorPortSpec),
            ("raw_fields", RawFieldSpec),
            ("state_bindings", StateBindingSpec),
        ):
            entries = getattr(self, name)
            if not isinstance(entries, (list, tuple)) or not all(isinstance(entry, cls) for entry in entries):
                raise _invalid(name, f"expected a sequence of {cls.__name__}")
            object.__setattr__(self, name, tuple(entries))
        self.validate()

    def validate(self) -> None:
        _unique(tuple(p.name for p in (*self.inputs, *self.outputs)), "ports")
        inputs = {p.name: p.shape[1] for p in self.inputs}
        outputs = {p.name: p.shape[1] for p in self.outputs}
        if set(inputs) not in ({"raw_frame"}, {"raw_frame", "prev_action"}):
            raise _invalid("inputs", "expected raw_frame and optional prev_action")
        if set(outputs) != {"actuator_targets", "policy_action"}:
            raise _invalid("outputs", "expected actuator_targets and policy_action")
        if len(self.state_bindings) != int("prev_action" in inputs):
            raise _invalid("state_bindings", "bind prev_action once if and only if present")
        if "prev_action" in inputs and inputs["prev_action"] != outputs["policy_action"]:
            raise _invalid("prev_action", "state width must equal the raw policy_action width")

        offset = 0
        segments: dict[str, list[RawFieldSpec]] = {}
        for field in self.raw_fields:
            if field.offset != offset:
                raise _invalid(field.source_key, f"expected contiguous offset {offset}")
            offset += field.width
            others = segments.setdefault(field.source_key.casefold(), [])
            for other in others:
                if (other.source_key, other.source, other.frame, other.missing_data) != (
                    field.source_key,
                    field.source,
                    field.frame,
                    field.missing_data,
                ):
                    raise _invalid(field.source_key, "conflicting source declarations")
                if field.component < other.component + other.width and other.component < field.component + field.width:
                    raise _invalid(field.source_key, "repeated source components")
            others.append(field)
        if offset != inputs["raw_frame"]:
            raise _invalid("raw_fields", "fields must exactly cover raw_frame")


@dataclass(frozen=True, slots=True)
class FixedTiming:
    physics_dt: float
    decimation: int

    def __post_init__(self) -> None:
        _number(self.physics_dt, "timing.physics_dt")
        _index(self.decimation, "timing.decimation", minimum=1)
        if self.physics_dt < 2**-149:
            raise _invalid("timing.physics_dt", "expected a positive float32 interval")
        _number(self.control_dt, "timing.control_dt")

    @property
    def control_dt(self) -> float:
        return self.physics_dt * self.decimation


@dataclass(frozen=True, slots=True)
class ActuatorTargetSpec:
    """One output column, named by its drive joint. Gains never select the mode."""

    drive: RobotRuntimeActuator
    coordinate: str
    coordinate_type: str
    target_mode: str
    unit: str
    lower_limit: float | None = None
    upper_limit: float | None = None
    safe_effort: float | None = None

    def __post_init__(self) -> None:
        if not isinstance(self.drive, RobotRuntimeActuator):
            raise _invalid("robot_runtime", "expected a drive")
        joint = self.drive.joint
        _name(joint, "robot_runtime.joint")
        if self.coordinate in ("twist", "swing1", "swing2"):
            kind, position, effort = "revolute", "rad", "N*m"
        elif self.coordinate in ("linear_x", "linear_y", "linear_z"):
            kind, position, effort = "prismatic", "m", "N"
        else:
            raise _invalid(joint, "unknown joint coordinate")
        if self.coordinate_type != kind or (self.target_mode, self.unit) not in (
            ("position", position),
            ("effort", effort),
        ):
            raise _invalid(joint, "inconsistent coordinate, target mode or unit")
        for key in ("default_position", "stiffness", "damping", "effort_limit"):
            _number(getattr(self.drive, key), f"{joint}.{key}")
        if self.drive.stiffness < 0 or self.drive.damping < 0 or self.drive.effort_limit <= 0:
            raise _invalid(joint, "invalid drive gains or effort limit")
        if self.lower_limit is not None or self.upper_limit is not None:
            if self.lower_limit is None or self.upper_limit is None:
                raise _invalid(joint, "both position limits required")
            _number(self.lower_limit, f"{joint}.lower_limit")
            _number(self.upper_limit, f"{joint}.upper_limit")
            if not self.lower_limit <= self.drive.default_position <= self.upper_limit:
                raise _invalid(joint, "default position outside limits")
        if self.target_mode == "effort":
            if self.safe_effort is None:
                raise _invalid(joint, "effort needs an explicit safe baseline")
            _number(self.safe_effort, f"{joint}.safe_effort")
            if abs(self.safe_effort) > self.drive.effort_limit:
                raise _invalid(joint, "safe effort outside limits")
        elif self.safe_effort is not None:
            raise _invalid(joint, "position baseline is the drive default")

    @property
    def baseline(self) -> float:
        return self.drive.default_position if self.safe_effort is None else self.safe_effort


@dataclass(frozen=True, slots=True)
class DeployContract:
    """Pre-export inputs only. robot_runtime is in actuator_targets column order."""

    task_id: str
    robot_id: str
    io_contract: PolicyIOContract
    input_contract: tuple[ResolvedInput, ...]
    control_interface: ControlInterface
    robot_runtime: tuple[ActuatorTargetSpec, ...]
    timing: FixedTiming
    format_version: int = 1

    def __post_init__(self) -> None:
        if type(self.format_version) is not int or self.format_version != 1:
            raise _invalid("format_version", "expected v1")
        _name(self.task_id, "task_id")
        _name(self.robot_id, "robot_id")
        if not isinstance(self.io_contract, PolicyIOContract) or not isinstance(self.timing, FixedTiming):
            raise _invalid("deploy", "expected a static I/O contract and fixed timing")
        if not isinstance(self.control_interface, ControlInterface):
            raise _invalid("control_interface", "expected ControlInterface")
        for name, cls in (("input_contract", ResolvedInput), ("robot_runtime", ActuatorTargetSpec)):
            entries = getattr(self, name)
            if not isinstance(entries, (tuple, list)) or not all(isinstance(entry, cls) for entry in entries):
                raise _invalid(name, f"expected a sequence of {cls.__name__}")
            object.__setattr__(self, name, tuple(entries))
        _unique(tuple(entry.spec.name for entry in self.input_contract), "input_contract")
        _unique(tuple(target.drive.joint for target in self.robot_runtime), "robot_runtime")
        targets = next(port for port in self.io_contract.outputs if port.name == "actuator_targets")
        if targets.shape[1] != len(self.robot_runtime):
            raise _invalid("actuator_targets", "expected one binding per actuator target")
