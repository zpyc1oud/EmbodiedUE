"""Gate A: a synthetic, scalar-checked actor across the legacy VM and three ORT graphs.

This exercises the layout boundary, not a trained checkpoint, UE or game physics.
"""

from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
from typing import Any

import numpy as np
import onnxruntime as ort
import pytest
import torch

from tests.parity.cases.uerl.generate_models import generate
from uerl.policy.artifact import PolicyArtifact
from uerl.policy.reference import ReferencePolicyRunner

_CASE = Path(__file__).parent / "cases" / "uerl"
_SPLIT = {"quat": 4, "linear_velocity": 3, "right": 1, "left": 1, "velocity": 3, "elapsed": 1, "prev_action": 2}
_OUTPUTS = ("actuator_targets", "policy_action")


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
        feeds = {
            "packed": {"raw_frame": frame, "prev_action": prior["packed"]},
            "stateless": {"raw_frame": frame},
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
