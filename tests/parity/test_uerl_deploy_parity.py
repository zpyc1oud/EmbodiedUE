"""Gate A: a synthetic, scalar-checked actor across the legacy VM and three ORT graphs.

This exercises the layout boundary, not a trained checkpoint, UE or game physics.
"""

from __future__ import annotations

import hashlib
import json
import math
from dataclasses import replace
from pathlib import Path
from typing import Any

import numpy as np
import onnxruntime as ort
import pytest
import torch

from tests.parity.cases.uerl.generate_models import generate
from tests.python.builders import build_chain_topology
from uerl.core.config.robot import ActuatorConfig, ResetConfig, RobotConfig, merge_robot_spec
from uerl.core.inputs import InputField, InputRegistry, InputSpec, StateInputFactory
from uerl.errors import ConfigError
from uerl.policy.artifact import PolicyArtifact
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
from uerl.policy.reference import ReferencePolicyRunner

_CASE = Path(__file__).parent / "cases" / "uerl"
_SPLIT = {"quat": 4, "linear_velocity": 3, "right": 1, "left": 1, "velocity": 3, "elapsed": 1, "prev_action": 2}
_OUTPUTS = ("actuator_targets", "policy_action")


_POSE = "robot.body.base_link.body_pose"
_LINEAR = "robot.body.base_link.body_linear_velocity"
_RIGHT = "robot.joint.right.joint_position"
_LEFT = "robot.joint.left.joint_position"


# Topology order differs from target order so a positional topology lookup fails.
_ROBOT = merge_robot_spec(
    RobotConfig(
        actuators=(ActuatorConfig("right", 10, 1, 8, 0.125, 0.5), ActuatorConfig("left", 10, 1, 8, -0.25, 0.5)),
        observations=(),
        reset=ResetConfig(()),
    ),
    build_chain_topology(("base_link", "left_link", "right_link"), ("left", "right")),
)


def _binding(artifact: PolicyArtifact, *, stateful: bool) -> tuple[DeployContract, InputRegistry]:
    # Register in another order; the generic sampler exposes xyz+xyzw, not a standalone quaternion.
    descriptors = (
        InputField(_LEFT, (), "rad", "constraint", "joint_position", "uerl.robot"),
        InputField(_RIGHT, (), "rad", "constraint", "joint_position", "uerl.robot"),
        InputField(_POSE, (7,), "m,quat_xyzw", "slot/local", "body_pose", "uerl.robot"),
        InputField(_LINEAR, (3,), "m/s", "slot/local", "body_linear_velocity", "uerl.robot"),
    )
    registry = InputRegistry()
    registry.register(StateInputFactory(descriptors))
    spec = InputSpec("state", "uerl.state", 1, {"fields": [d.name for d in descriptors]})
    inputs: tuple[TensorPortSpec, ...] = (TensorPortSpec("raw_frame", (1, 13), "physical_frame"),)
    if stateful:
        inputs += (TensorPortSpec("prev_action", (1, 2), "previous_policy_action"),)
    io = PolicyIOContract(
        inputs=inputs,
        outputs=(
            TensorPortSpec("actuator_targets", (1, 2), "actuator_target"),
            TensorPortSpec("policy_action", (1, 2), "raw_policy_action"),
        ),
        state_bindings=(StateBindingSpec("policy_action", "prev_action", "zeros"),) if stateful else (),
        raw_fields=(
            RawFieldSpec(0, 4, "provider", _POSE, 3, "quat_xyzw", "slot/local"),
            RawFieldSpec(4, 3, "provider", _LINEAR, 0, "m/s", "slot/local"),
            RawFieldSpec(7, 1, "provider", _RIGHT, 0, "rad", "constraint"),
            RawFieldSpec(8, 1, "provider", _LEFT, 0, "rad", "constraint"),
            RawFieldSpec(9, 2, "command", "velocity", 0, "m/s", "body"),
            RawFieldSpec(11, 1, "command", "velocity", 2, "rad/s", "body"),
            RawFieldSpec(12, 1, "clock", "episode_elapsed_s", 0, "s", "coordinate-free"),
        ),
    )
    contract = DeployContract(
        task_id=artifact.task_id,
        robot_id=artifact.robot_id,
        io_contract=io,
        input_contract=registry.compile((spec,)).inputs,
        control_interface=artifact.control_interface,
        robot_runtime=tuple(
            ActuatorTargetSpec(d, "twist", "revolute", "position", "rad", lower_limit=-1, upper_limit=1)
            for d in artifact.robot_runtime.actuators
        ),
        timing=FixedTiming(0.005, 4),
    )
    return contract, registry


def _snapshot(frame: list[float]) -> dict[str, list[float]]:
    return {
        _LEFT: frame[8:9],
        "episode_elapsed_s": frame[12:],
        "velocity": frame[9:12],
        _RIGHT: frame[7:8],
        _LINEAR: frame[4:7],
        _POSE: [6, -5, 4, *frame[:4]],
    }


def test_output_columns_follow_actuator_order_not_topology_order() -> None:
    contract, registry = _binding(PolicyArtifact.read(_CASE / "legacy.uerlpol"), stateful=True)
    wrong = replace(contract, robot_runtime=tuple(reversed(contract.robot_runtime)))
    with pytest.raises(ConfigError, match="joint order"):
        resolve_frame_layout(wrong, registry, robot_spec=_ROBOT)


def test_masked_measurements_never_become_valid_zeros() -> None:
    contract, registry = _binding(PolicyArtifact.read(_CASE / "legacy.uerlpol"), stateful=False)
    layout = resolve_frame_layout(contract, registry, robot_spec=_ROBOT)
    sample = _snapshot(_samples()[0]["raw_frame"])
    missing = np.ma.array(sample[_LINEAR], dtype=np.float32, mask=[False, True, False])
    with pytest.raises(ConfigError):
        pack_raw_frame(layout, {**sample, _LINEAR: missing})


def test_invalid_pose_clock_and_command_fail_before_inference() -> None:
    contract, registry = _binding(PolicyArtifact.read(_CASE / "legacy.uerlpol"), stateful=True)
    layout = resolve_frame_layout(contract, registry, robot_spec=_ROBOT)
    sample = _snapshot(_samples()[1]["raw_frame"])
    for invalid in (
        {_POSE: [0] * 7},
        {_POSE: [0, 0, 0, 0, 0, 0, 1.02]},
        {"episode_elapsed_s": [-0.01]},
        {"episode_elapsed_s": [-1e-50]},
        {"velocity": [0.0, 1.0]},
    ):
        with pytest.raises(ConfigError):
            pack_raw_frame(layout, {**sample, **invalid})
    raw = contract.io_contract.raw_fields
    for index, field in (
        (0, replace(raw[0], component=1)),
        (4, replace(raw[4], unit="cm/s")),
        (5, replace(raw[5], unit="m/s")),
        (6, replace(raw[6], unit="ms")),
    ):
        io = replace(contract.io_contract, raw_fields=(*raw[:index], field, *raw[index + 1 :]))
        with pytest.raises(ConfigError):
            resolve_frame_layout(replace(contract, io_contract=io), registry, robot_spec=_ROBOT)


def _samples() -> list[dict[str, Any]]:
    payload = json.loads((_CASE / "probe.expected.json").read_text(encoding="utf-8"))
    steps = payload["steps"]
    assert isinstance(steps, list) and len(steps) == 64
    return steps


def _scalar_action(frame: list[float], prior: list[float]) -> list[float]:
    """Independent R^T matrix expansion in Python doubles, no VM/ORT or tensor code."""
    x, y, z, w, vx, vy, vz, right, left, cx, cy, yaw, elapsed = frame
    bx = (1 - 2 * (y * y + z * z)) * vx + 2 * (x * y + z * w) * vy + 2 * (x * z - y * w) * vz
    by = 2 * (x * y - z * w) * vx + (1 - 2 * (x * x + z * z)) * vy + 2 * (y * z + x * w) * vz
    bz = 2 * (x * z + y * w) * vx + 2 * (y * z - x * w) * vy + (1 - 2 * (x * x + y * y)) * vz
    return [
        bx + bz / 2 + right + cx / 2 - yaw / 4 + math.sin(4 * math.pi * elapsed) / 4 + prior[0] / 2,
        -by / 2 + left - cy + yaw / 2 - math.cos(4 * math.pi * elapsed) / 4 - prior[1] / 4,
    ]


def _scalar_targets(raw: list[float]) -> list[float]:
    return [zero + max(-1.0, min(1.0, value)) / 2 for zero, value in zip((0.125, -0.25), raw, strict=True)]


def test_probe_expected_from_scalar_equations_and_prior_raw_action() -> None:
    steps = _samples()
    prior = [0.0, 0.0]
    for index, row in enumerate(steps):
        assert row["reset"] is (index in (0, 32))
        if row["reset"]:
            prior = [0.0, 0.0]
        frame = row["raw_frame"]
        assert frame[12] == (index % 32) / 50
        assert row["prev_action"] == pytest.approx(prior, abs=1e-12)
        for prefix, history in (("stateless_", [0.0, 0.0]), ("", prior)):
            raw = _scalar_action(frame, history)
            assert row[prefix + "policy_action"] == pytest.approx(raw, abs=1e-12)
            assert row[prefix + "actuator_targets"] == pytest.approx(_scalar_targets(raw), abs=1e-12)
        prior = row["policy_action"]
    # At reset: raw right exactly on the clip boundary, then above it.
    assert steps[0]["policy_action"] == [1.0, -0.25]
    assert steps[1]["policy_action"][0] > 1
    assert steps[1]["actuator_targets"][0] == 0.625
    assert steps[32]["raw_frame"][4:] == [0] * 9


def test_four_sensor_rows_match_the_legacy_fixture() -> None:
    payload = json.loads((_CASE / "probe.expected.json").read_text(encoding="utf-8"))
    source = (_CASE.parent / "deploy/phantomx/multistep_walk.json").read_text(encoding="utf-8")
    assert hashlib.sha256(source.encode()).hexdigest() == payload["source_sha256"]
    for row, original in zip(_samples()[60:], json.loads(source)["steps"], strict=True):
        state = original["raw_state"]
        assert row["raw_frame"][:12] == [
            *state["robot.body.base_link.body_pose"][3:],
            *state["robot.body.base_link.body_linear_velocity"],
            *state["robot.joint.c1_rf.joint_position"],
            *state["robot.joint.c1_lf.joint_position"],
            *original["commands"]["velocity"],
        ]


def test_regenerating_models_cannot_rewrite_expected(tmp_path: Path) -> None:
    generate(tmp_path)
    files = {"legacy.uerlpol", "packed.onnx", "stateless.onnx", "split.onnx"}
    assert {path.name for path in tmp_path.iterdir()} == files
    for name in files:
        assert (tmp_path / name).read_bytes() == (_CASE / name).read_bytes()


def _compare(actual: np.ndarray[Any, Any], expected: list[float], label: str) -> float:
    assert actual.dtype == np.float32 and actual.shape == (1, len(expected)), label
    delta = float(np.max(np.abs(actual[0] - np.asarray(expected, dtype=np.float64))))
    assert delta < 1e-4, f"{label} max absolute error {delta}"
    return delta


@pytest.mark.parametrize("feedback", [False, True], ids=["same-history", "closed-loop"])
def test_probe_replay(feedback: bool) -> None:
    artifact = PolicyArtifact.read(_CASE / "legacy.uerlpol")
    legacy = ReferencePolicyRunner(artifact)
    options = ort.SessionOptions()
    options.intra_op_num_threads = 1
    sessions = {
        name: ort.InferenceSession(str(_CASE / f"{name}.onnx"), options, providers=["CPUExecutionProvider"])
        for name in ("packed", "split", "stateless")
    }
    ports = {"packed": {"prev_action": 2, "raw_frame": 13}, "stateless": {"raw_frame": 13}, "split": _SPLIT}
    for name, session in sessions.items():
        output_names = tuple(reversed(_OUTPUTS)) if name == "packed" else _OUTPUTS
        assert [(p.name, p.type, p.shape) for p in session.get_inputs()] == [
            (key, "tensor(float)", [1, width]) for key, width in ports[name].items()
        ]
        assert [(p.name, p.type, p.shape) for p in session.get_outputs()] == [
            (key, "tensor(float)", [1, 2]) for key in output_names
        ]

    layouts = {}
    for name in ("packed", "stateless"):
        contract, registry = _binding(artifact, stateful=name == "packed")
        layouts[name] = resolve_frame_layout(contract, registry, robot_spec=_ROBOT)
        io = contract.io_contract
        assert {p.name: p.shape for p in io.inputs} == {p.name: tuple(p.shape) for p in sessions[name].get_inputs()}
        assert {p.name: p.shape for p in io.outputs} == {p.name: tuple(p.shape) for p in sessions[name].get_outputs()}
        assert [t.drive.joint for t in contract.robot_runtime] == ["right", "left"]
    prior: dict[str, np.ndarray[Any, Any]] = {}
    max_error: dict[str, float] = {}
    for index, row in enumerate(_samples()):
        frame = np.asarray([row["raw_frame"]], dtype=np.float32)
        expected_prior = np.asarray([row["prev_action"]], dtype=np.float32)
        if row["reset"]:
            legacy.reset()
            prior = {name: np.zeros_like(expected_prior) for name in ("legacy", "packed", "split")}
        for name in prior:
            if not feedback:
                prior[name] = expected_prior
            _compare(prior[name], row["prev_action"], f"{name} step {index} history")
        quat, linear, right, left, velocity, elapsed = np.split(frame, [4, 7, 8, 9, 12], axis=1)
        result = legacy.step(
            {
                key: torch.from_numpy(value)
                for key, value in zip(
                    artifact.observation_plan.state_requirements, (quat, linear, right, left), strict=True
                )
            },
            {"velocity": torch.from_numpy(velocity)},
            episode_elapsed_s=float(elapsed[0, 0]),
            previous_action=None if feedback else torch.from_numpy(expected_prior),
        )
        packed = {key: pack_raw_frame(layout, _snapshot(row["raw_frame"])) for key, layout in layouts.items()}
        for sample in packed.values():
            np.testing.assert_array_equal(sample, frame)
        feeds = {
            "packed": {"raw_frame": packed["packed"], "prev_action": prior["packed"]},
            "stateless": {"raw_frame": packed["stateless"]},
            "split": dict(zip(_SPLIT, (quat, linear, right, left, velocity, elapsed, prior["split"]), strict=True)),
        }
        values = {"legacy": [result["robot.actuator.target"].numpy(), result["action"].numpy()]}
        for name, session in sessions.items():
            values[name] = session.run(list(_OUTPUTS), feeds[name])
        for name, outputs in values.items():
            prefix = "stateless_" if name == "stateless" else ""
            for key, value in zip(_OUTPUTS, outputs, strict=True):
                label = f"{name}.{key}"
                error = _compare(value, row[prefix + key], f"{label} step {index}")
                max_error[label] = max(max_error.get(label, 0.0), error)
            if name in prior:
                prior[name] = outputs[1]
    print(f"feedback={feedback}, max absolute errors: {max_error}")
