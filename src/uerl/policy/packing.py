"""Resolve native field names once and pack already sampled, canonical SI values.

No sensor reads, unit conversion, command arbitration, timeouts, or history
updates happen here. An expired command is absent from the caller's snapshot.
"""

from __future__ import annotations

import math
from collections.abc import Mapping, Sequence
from dataclasses import dataclass

import numpy as np
from numpy.typing import NDArray

from uerl.core.config.robot import RobotSpec
from uerl.core.inputs import InputField, InputRegistry

from .io_contract import DeployContract, RawFieldSpec, _invalid, _number, _unique
from .schema import RobotRuntimeActuator

_ELAPSED = "episode_elapsed_s"


@dataclass(frozen=True, slots=True)
class _BoundField:
    field: RawFieldSpec
    source_width: int
    default: tuple[float, ...] | None = None


FrameLayout = tuple[_BoundField, ...]


def _provider_unit(descriptor: InputField, field: RawFieldSpec) -> str:
    if descriptor.unit == "m,quat_xyzw":
        # A pose contains two different quantities. Never cut through its quaternion.
        units = {(0, 7): "m,quat_xyzw", (0, 3): "m", (3, 4): "quat_xyzw"}
        if descriptor.width != 7 or (field.component, field.width) not in units:
            raise _invalid(field.source_key, "expected xyz, xyzw, or the complete pose")
        return units[field.component, field.width]
    if descriptor.unit == "quat_xyzw" and (descriptor.width != 4 or field.width != 4):
        raise _invalid(field.source_key, "expected a complete xyzw quaternion")
    return descriptor.unit


def _host_names(values: Sequence[str], path: str) -> frozenset[str]:
    if isinstance(values, (str, bytes, bytearray)) or not isinstance(values, Sequence):
        raise _invalid(path, "expected a sequence of complete identifiers")
    names = tuple(values)
    _unique(names, path)
    return frozenset(names)


def _check_targets(contract: DeployContract, robot_spec: RobotSpec) -> None:
    """InputField carries no joint index. Use the Run's actual actuator projection, not sensor name parsing."""
    if not isinstance(robot_spec, RobotSpec) or len(contract.robot_runtime) != len(robot_spec.actuators):
        raise _invalid("robot_runtime", "expected one target per bound RobotSpec actuator")
    joints = robot_spec.topology.joints
    _unique(tuple(joint.name for joint in joints), "topology.joints")
    for index, (target, actuator) in enumerate(zip(contract.robot_runtime, robot_spec.actuators, strict=True)):
        name = target.drive.joint
        if (
            type(actuator.index) is not int
            or actuator.index != index
            or type(actuator.joint_index) is not int
            or not 0 <= actuator.joint_index < len(joints)
        ):
            raise _invalid(name, "invalid actuator column or topology index")
        joint = joints[actuator.joint_index]
        if (
            type(joint.degrees_of_freedom) is not int
            or joint.degrees_of_freedom != 1
            or joint.unit != ("m" if joint.coordinate_type == "prismatic" else "rad")
            or joint.name != actuator.joint
            or joint.child_body_index != actuator.body_index
            or (joint.coordinate, joint.coordinate_type) != (actuator.coordinate, actuator.coordinate_type)
            or (joint.lower_limit, joint.upper_limit) != (target.lower_limit, target.upper_limit)
        ):
            raise _invalid(name, "actuator or position limits disagree with the bound topology")
        if (target.coordinate, target.coordinate_type, target.target_mode, target.unit) != (
            actuator.coordinate,
            actuator.coordinate_type,
            actuator.target_mode,
            actuator.target_unit,
        ):
            raise _invalid(name, "target axis, mode or unit differs from the bound actuator")
        if target.drive != RobotRuntimeActuator(
            actuator.joint, actuator.stiffness, actuator.damping, actuator.effort_limit, actuator.default_pos
        ):
            raise _invalid(name, "joint order or drive parameters differ from the bound actuator")


def resolve_frame_layout(
    contract: DeployContract,
    registry: InputRegistry,
    *,
    robot_spec: RobotSpec,
    attachments: Sequence[str] = (),
    scene_bindings: Sequence[str] = (),
) -> FrameLayout:
    """Check persisted descriptors against installed providers and host bindings before use."""
    _check_targets(contract, robot_spec)
    compiled = registry.compile(tuple(entry.spec for entry in contract.input_contract))
    if compiled.inputs != contract.input_contract:
        raise _invalid("input_contract", "installed provider and declared fields differ")
    attachment_names = _host_names(attachments, "attachments")
    scene_names = _host_names(scene_bindings, "scene_bindings")
    for entry in compiled.inputs:
        spec = entry.spec
        if spec.attachment is not None and spec.attachment not in attachment_names:
            raise _invalid(spec.name, f"missing attachment {spec.attachment}")
        if not set(spec.scene_bindings).issubset(scene_names):
            raise _invalid(spec.name, "missing scene binding")

    providers = {item.descriptor.name: item.descriptor for item in compiled.fields}
    controls = contract.control_interface
    channels = {channel.name: channel for channel in controls.channels}
    _unique((*providers, *channels, _ELAPSED), "sources")
    for spec_channel in channels.values():
        for group in (spec_channel.default_values, spec_channel.recommended_min, spec_channel.recommended_max):
            for value in group:
                _number(value, spec_channel.name)

    layout: list[_BoundField] = []
    for field in contract.io_contract.raw_fields:
        key = field.source_key
        end = field.component + field.width
        default = None
        if field.source == "provider":
            descriptor = providers.get(key)
            if descriptor is None:
                raise _invalid(key, "missing provider field")
            width = descriptor.width
            if field.unit != _provider_unit(descriptor, field) or field.frame != descriptor.frame:
                raise _invalid(key, "provider unit or coordinate frame differs")
        elif field.source == "command":
            channel = channels.get(key)
            if channel is None:
                raise _invalid(key, "missing command channel")
            width = channel.width
            if any(unit != field.unit for unit in channel.units[field.component : end]):
                raise _invalid(key, "command component units differ")
            planar = controls.locomotion is not None and key == controls.locomotion.channel
            if field.frame not in ("body", "world", "coordinate-free") or (planar and field.frame != "body"):
                raise _invalid(key, "invalid command frame")
            if field.missing_data == "channel_default":
                default = channel.default_values
        else:
            width = 1
            if (key, field.unit, field.frame) != (_ELAPSED, "s", "coordinate-free"):
                raise _invalid(key, "expected elapsed episode time in seconds")
        if end > width:
            raise _invalid(key, f"component range exceeds source width {width}")
        layout.append(_BoundField(field, width, default))
    return tuple(layout)


def _sample(key: str, value: object, width: int) -> NDArray[np.float32]:
    if isinstance(value, np.ndarray):
        if (
            np.ma.isMaskedArray(value)
            or value.shape != (width,)
            or value.dtype != np.float32
            or not np.isfinite(value).all()
        ):
            raise _invalid(key, f"expected finite float32[{width}]")
        return value
    if not isinstance(value, (tuple, list)) or len(value) != width:
        raise _invalid(key, f"expected {width} numeric components")
    for number in value:
        _number(number, key)
    return np.asarray(value, dtype=np.float32)


def pack_raw_frame(layout: FrameLayout, samples: Mapping[str, object]) -> NDArray[np.float32]:
    """Copy named snapshot components in the declared order into float32[1,W]."""
    _unique(tuple(samples), "samples")
    names = {key.casefold() for key in samples}
    chunks: list[NDArray[np.float32]] = []
    sources: dict[str, NDArray[np.float32]] = {}
    for binding in layout:
        field = binding.field
        key = field.source_key
        if key not in sources:
            if key not in samples and (binding.default is None or key.casefold() in names):
                raise _invalid(key, "required sample is absent or misnamed")
            sources[key] = _sample(key, samples.get(key, binding.default), binding.source_width)
        values = sources[key][field.component : field.component + field.width]
        if field.unit in ("m,quat_xyzw", "quat_xyzw") and not math.isclose(
            math.hypot(*values[-4:]), 1.0, rel_tol=1e-6, abs_tol=1e-6
        ):
            raise _invalid(key, "expected a normalized xyzw quaternion")
        if field.source == "clock" and values[0] < 0:
            raise _invalid(key, "negative episode time")
        chunks.append(values)
    return np.concatenate(chunks).reshape(1, -1)
