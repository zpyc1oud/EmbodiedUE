"""Validate the v1 deployment boundary without invoking training, UE, or the old parser."""

from __future__ import annotations

import json
import subprocess
import sys
from dataclasses import replace
from pathlib import Path
from typing import Any

import numpy as np
import pytest

from tests.python.builders import build_cartpole_robot_spec
from uerl.core.inputs import InputField, InputRegistry, InputSpec, RayGroundFactory, StateInputFactory
from uerl.core.inputs.serialization import parse_input_contract
from uerl.errors import ConfigError
from uerl.policy.control_interface import ControlChannelSpec, ControlInterface
from uerl.policy.io_contract import (
    ActuatorTargetSpec,
    DeployContract,
    FixedTiming,
    PolicyIOContract,
    RawFieldSpec,
    StateBindingSpec,
    TensorPortSpec,
)
from uerl.policy.packing import pack_raw_frame, resolve_frame_layout
from uerl.policy.schema import RobotRuntimeActuator

# examples/external-direct-cartpole is the DirectTask, not the built-in Manager.
_ROBOT = build_cartpole_robot_spec()
# Deliberately use an order different from the negotiated provider descriptor.
_CART = (
    ("pole", "joint_position", "rad", -0.125),
    ("pole", "joint_velocity", "rad/s", 2.75),
    ("cart", "joint_position", "m", 0.875),
    ("cart", "joint_velocity", "m/s", -0.75),
)
_FIELDS = tuple(
    InputField(f"robot.joint.{joint}.{kind}", (), unit, "constraint", kind, "uerl.robot")
    for joint, kind, unit, _ in _CART
)
_SAMPLES = {field.name: [values[-1]] for field, values in zip(_FIELDS, _CART, strict=True)}


def _registry() -> InputRegistry:
    registry = InputRegistry()
    registry.register(StateInputFactory(_FIELDS))
    return registry


def _cart() -> DeployContract:
    spec = InputSpec("state", "uerl.state", 1, {"fields": [field.name for field in reversed(_FIELDS)]})
    return DeployContract(
        task_id="UERL-DirectCartPole-v0",
        robot_id="uerl.robot.skeletal_mesh",
        io_contract=PolicyIOContract(
            inputs=(TensorPortSpec("raw_frame", (1, 4), "physical_frame"),),
            outputs=(
                TensorPortSpec("actuator_targets", (1, 1), "actuator_target"),
                TensorPortSpec("policy_action", (1, 1), "raw_policy_action"),
            ),
            raw_fields=tuple(
                RawFieldSpec(index, 1, "provider", field.name, 0, field.unit, field.frame)
                for index, field in enumerate(_FIELDS)
            ),
        ),
        input_contract=_registry().compile((spec,)).inputs,
        control_interface=ControlInterface("custom"),
        robot_runtime=(
            ActuatorTargetSpec(
                RobotRuntimeActuator("cart", 0, 1, 100, 0),
                "linear_x",
                "prismatic",
                "effort",
                "N",
                lower_limit=-1,
                upper_limit=1,
                safe_effort=0,
            ),
        ),
        timing=FixedTiming(1.0 / 120.0, 2),
    )


def test_contract_and_packer_do_not_load_torch_or_runtime() -> None:
    subprocess.run(
        [
            sys.executable,
            "-c",
            "import sys, uerl.policy.packing; assert {'torch','onnxruntime'}.isdisjoint(sys.modules)",
        ],
        check=True,
    )


def test_target_is_checked_against_the_bound_cart_axis() -> None:
    contract = _cart()
    target = contract.robot_runtime[0]
    for wrong in (
        replace(target, coordinate="twist", coordinate_type="revolute", unit="N*m"),
        replace(target, coordinate="linear_y"),
        replace(target, target_mode="position", unit="m", safe_effort=None),
        replace(target, drive=replace(target.drive, joint="pole")),
        replace(target, drive=replace(target.drive, damping=0.25)),
        replace(target, lower_limit=-2, upper_limit=2),
    ):
        with pytest.raises(ConfigError, match=r"cart|pole"):
            resolve_frame_layout(replace(contract, robot_runtime=(wrong,)), _registry(), robot_spec=_ROBOT)


def test_bind_checks_the_reflected_joint_and_does_not_infer_mode_from_stiffness() -> None:
    contract = _cart()
    actuator = _ROBOT.actuators[0]
    cart, pole = _ROBOT.topology.joints
    for wrong in (
        replace(_ROBOT, actuators=(replace(actuator, joint_index=1),)),
        replace(_ROBOT, topology=replace(_ROBOT.topology, joints=(replace(cart, unit="rad"), pole))),
        replace(_ROBOT, topology=replace(_ROBOT.topology, joints=(replace(cart, degrees_of_freedom=True), pole))),
    ):
        with pytest.raises(ConfigError, match="topology"):
            resolve_frame_layout(contract, _registry(), robot_spec=wrong)
    explicit = replace(_ROBOT, actuators=(replace(actuator, target_mode="position", target_unit="m"),))
    position = replace(contract.robot_runtime[0], target_mode="position", unit="m", safe_effort=None)
    resolve_frame_layout(replace(contract, robot_runtime=(position,)), _registry(), robot_spec=explicit)


def test_positive_effort_limit_cannot_round_to_zero() -> None:
    target = _cart().robot_runtime[0]
    with pytest.raises(ConfigError, match="effort_limit"):
        replace(target, drive=replace(target.drive, effort_limit=1e-50))


def test_direct_cartpole_uses_declared_order_si_and_zero_effort_baseline() -> None:
    contract = _cart()
    layout = resolve_frame_layout(contract, _registry(), robot_spec=_ROBOT)
    frame = pack_raw_frame(layout, dict(reversed(_SAMPLES.items())))
    assert frame.dtype == np.float32 and frame.shape == (1, 4)
    np.testing.assert_array_equal(frame, [[-0.125, 2.75, 0.875, -0.75]])
    assert contract.robot_runtime[0].baseline == 0
    assert contract.timing.control_dt == 1.0 / 60.0
    assert (
        replace(contract.io_contract, outputs=tuple(reversed(contract.io_contract.outputs))).outputs[0].name
        == "policy_action"
    )


@pytest.mark.parametrize("shape", [(True, 4), (1, False), (1, -1), (2, 4), (1, 2**31), (1, 4, 1), (1, "W")])
def test_static_rank_two_float32_only(shape: Any) -> None:
    with pytest.raises(ConfigError):
        TensorPortSpec("raw_frame", shape, "physical_frame")


def test_dtype_must_be_the_explicit_wire_string() -> None:
    dtype: Any = np.dtype("float32")
    with pytest.raises(ConfigError):
        TensorPortSpec("raw_frame", (1, 4), "physical_frame", dtype)


def test_invalid_ports_and_state() -> None:
    io = _cart().io_contract
    raw = io.inputs[0]
    prev = TensorPortSpec("prev_action", (1, 1), "previous_policy_action")
    state = StateBindingSpec("policy_action", "prev_action", "zeros")
    back = replace(io, inputs=(prev, raw), state_bindings=(state,))
    for change in (
        {"inputs": (raw, raw)},
        {"outputs": (io.outputs[0],)},
        {"state_bindings": (state, state)},
        {"inputs": (prev,)},
        {"inputs": (replace(prev, shape=(1, 2)), raw)},
        {"state_bindings": ()},
    ):
        with pytest.raises(ConfigError):
            replace(back, **change)
    with pytest.raises(ConfigError):
        replace(io, state_bindings=(state,))
    with pytest.raises(ConfigError):
        replace(state, output="actuator_targets")
    with pytest.raises(ConfigError):
        replace(state, init="ones")
    with pytest.raises(ConfigError):
        replace(raw, dtype="float64")
    with pytest.raises(ConfigError):
        replace(raw, name="RAW_FRAME")
    with pytest.raises(ConfigError):
        replace(raw, semantic="raw_policy_action")


def test_duplicate_hole_overlap_bounds_and_unknown_sources() -> None:
    io = _cart().io_contract
    first, second, *tail = io.raw_fields
    for change in (
        {"offset": True},
        {"offset": 0},
        {"offset": 2},
        {"component": False},
        {"width": 0},
        {"width": 2**31},
        {"source_key": first.source_key.upper()},
        {"source_key": first.source_key},
        {"source_key": "None"},
        {"source": "training"},
        {"missing_data": "channel_default"},
    ):
        with pytest.raises(ConfigError):
            replace(io, raw_fields=(first, replace(second, **change), *tail))
    with pytest.raises(ConfigError):
        replace(io, raw_fields=io.raw_fields[:-1])


@pytest.mark.parametrize("value", [True, float("nan"), float("inf"), 10**400, 1e40, "1", None])
def test_invalid_physical_values(value: Any) -> None:
    contract = _cart()
    layout = resolve_frame_layout(contract, _registry(), robot_spec=_ROBOT)
    with pytest.raises(ConfigError):
        pack_raw_frame(layout, {**_SAMPLES, _FIELDS[0].name: [value]})
    with pytest.raises(ConfigError):
        FixedTiming(value, 4)
    with pytest.raises(ConfigError):
        replace(contract.robot_runtime[0], safe_effort=value)


def test_version_timing_target_mapping_and_limits() -> None:
    contract = _cart()
    target = contract.robot_runtime[0]
    with pytest.raises(ConfigError):
        FixedTiming(1e38, 4)
    for value in (True, 0, -1, 2**31):
        with pytest.raises(ConfigError):
            FixedTiming(0.005, value)
    for change in (
        {"format_version": True},
        {"format_version": 2},
        {"task_id": " "},
        {"robot_id": ""},
        {"robot_runtime": ()},
        {"robot_runtime": (target, target)},
    ):
        with pytest.raises(ConfigError):
            replace(contract, **change)
    for target_change in (
        {"unit": "N*m"},
        {"coordinate": "twist"},
        {"coordinate_type": "revolute"},
        {"target_mode": "position"},
        {"safe_effort": 101},
        {"safe_effort": None},
        {"lower_limit": 1, "upper_limit": 2},
        {"lower_limit": None},
        {"drive": replace(target.drive, effort_limit=0)},
    ):
        with pytest.raises(ConfigError):
            replace(target, **target_change)
    # Stiffness is zero: the explicit position mode must still win.
    position = replace(
        target, drive=replace(target.drive, default_position=0.125), target_mode="position", unit="m", safe_effort=None
    )
    assert position.baseline == 0.125
    assert replace(target, drive=position.drive).baseline == 0
    assert replace(position, coordinate="twist", coordinate_type="revolute", unit="rad").baseline == 0.125


def test_provider_metadata_and_scene_are_checked_before_sampling() -> None:
    contract = _cart()
    rows = parse_input_contract(json.loads((Path(__file__).parent / "cases/inputs/contract.json").read_text()))
    io = replace(
        contract.io_contract,
        inputs=(TensorPortSpec("raw_frame", (1, 2), "physical_frame"),),
        raw_fields=(
            contract.io_contract.raw_fields[0],
            RawFieldSpec(1, 1, "provider", "input.ground.clearance", 0, "m", "world/z-relative"),
        ),
    )
    bound = replace(contract, io_contract=io, input_contract=tuple(reversed(rows)))
    registry = _registry()
    with pytest.raises(ConfigError, match="not installed"):
        resolve_frame_layout(bound, registry, robot_spec=_ROBOT)
    registry.register(RayGroundFactory())
    with pytest.raises(ConfigError, match="attachment"):
        resolve_frame_layout(bound, registry, robot_spec=_ROBOT, scene_bindings=("ground",))
    with pytest.raises(ConfigError, match="scene"):
        resolve_frame_layout(bound, registry, robot_spec=_ROBOT, attachments=("root",))
    layout = resolve_frame_layout(bound, registry, robot_spec=_ROBOT, attachments=("root",), scene_bindings=("ground",))
    frame = pack_raw_frame(layout, {"input.ground.clearance": [0.0], _FIELDS[0].name: [0.25]})
    np.testing.assert_array_equal(frame, [[0.25, 0]])
    bad = replace(rows[0], spec=replace(rows[0].spec, provider_version=2))
    with pytest.raises(ConfigError, match="version"):
        resolve_frame_layout(replace(contract, input_contract=(bad,)), registry, robot_spec=_ROBOT)
    bad = replace(rows[0], fields=(replace(rows[0].fields[0], shape=(2,)),))
    with pytest.raises(ConfigError):
        resolve_frame_layout(replace(contract, input_contract=(bad,)), registry, robot_spec=_ROBOT)


@pytest.mark.parametrize(
    "attachments,bindings",
    [
        ("farm", ("g",)),
        (("arm",), "ground"),
        ("arm", ("g",)),
        (("arm",), "g"),
        (("farm",), ("g",)),
        (("arm",), ("ground",)),
        (b"arm", ("g",)),
        (("arm",), b"g"),
    ],
)
def test_host_bindings_require_sequences_of_exact_identifiers(attachments: Any, bindings: Any) -> None:
    registry = _registry()
    registry.register(RayGroundFactory())
    ray = InputSpec("probe", "uerl.ray_ground", 1, attachment="arm", scene_bindings=("g",))
    field = RawFieldSpec(0, 1, "provider", "input.probe.height", 0, "m", "world/z-relative")
    cart = _cart()
    io = replace(cart.io_contract, raw_fields=(field, *cart.io_contract.raw_fields[1:]))
    contract = replace(cart, io_contract=io, input_contract=registry.compile((cart.input_contract[0].spec, ray)).inputs)
    resolve_frame_layout(contract, registry, robot_spec=_ROBOT, attachments=("arm",), scene_bindings=["g"])
    with pytest.raises(ConfigError):
        resolve_frame_layout(contract, registry, robot_spec=_ROBOT, attachments=attachments, scene_bindings=bindings)


def test_missing_wrong_or_ambiguous_samples_fail() -> None:
    contract = _cart()
    layout = resolve_frame_layout(contract, _registry(), robot_spec=_ROBOT)
    name = _FIELDS[0].name
    for invalid in ({}, {**_SAMPLES, name: [0, 1]}, {**_SAMPLES, name.upper(): [1]}, {**_SAMPLES, name: np.ones(1)}):
        with pytest.raises(ConfigError):
            pack_raw_frame(layout, invalid)
    for change in ({"component": 1}, {"unit": "deg"}, {"frame": "world"}, {"source_key": "missing"}):
        first, *rest = contract.io_contract.raw_fields
        io = replace(contract.io_contract, raw_fields=(replace(first, **change), *rest))
        with pytest.raises(ConfigError):
            resolve_frame_layout(replace(contract, io_contract=io), _registry(), robot_spec=_ROBOT)


def test_command_timeout_is_decided_by_caller_and_default_is_opt_in() -> None:
    contract = _cart()
    channel = ControlChannelSpec("command", 1, (0.125,), (-2.0,), (2.0,), ("m/s",))
    controls = ControlInterface("custom", channels=(channel,))
    field = RawFieldSpec(0, 1, "command", "command", 0, "m/s", "body")
    io = replace(contract.io_contract, raw_fields=(field, *contract.io_contract.raw_fields[1:]))
    with pytest.raises(ConfigError, match="command"):
        resolve_frame_layout(replace(contract, io_contract=io), _registry(), robot_spec=_ROBOT)
    required = replace(contract, io_contract=io, control_interface=controls)
    with pytest.raises(ConfigError, match="command"):
        pack_raw_frame(resolve_frame_layout(required, _registry(), robot_spec=_ROBOT), _SAMPLES)
    defaulted = replace(io, raw_fields=(replace(field, missing_data="channel_default"), *io.raw_fields[1:]))
    layout = resolve_frame_layout(replace(required, io_contract=defaulted), _registry(), robot_spec=_ROBOT)
    assert pack_raw_frame(layout, {**_SAMPLES, "command": [0.0]})[0, 0] == 0
    assert pack_raw_frame(layout, _SAMPLES)[0, 0] == 0.125
    with pytest.raises(ConfigError):
        pack_raw_frame(layout, {**_SAMPLES, "command": [float("nan")]})
    duplicate = replace(controls, channels=(channel, replace(channel, name="COMMAND")))
    with pytest.raises(ConfigError):
        resolve_frame_layout(replace(required, control_interface=duplicate), _registry(), robot_spec=_ROBOT)
