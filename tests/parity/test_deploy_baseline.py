from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
from typing import Any

import numpy as np
import pytest
import torch

from kinegen.core.mdp.executor import PlanExecutor, PlanInputs
from kinegen.core.mdp.plan import ObservationPlan, PlanOp
from kinegen.policy.artifact import PolicyArtifact
from kinegen.policy.reference import ReferencePolicyRunner
from tests.parity.helpers import flatten_command_targets

_REPO = Path(__file__).resolve().parents[2]
_BASELINE_DIR = Path(__file__).resolve().parent / "fixtures" / "deploy_baseline"
_MANIFEST_PATH = _BASELINE_DIR / "manifest.json"
_CURRENT_ARTIFACTS_PATH = _BASELINE_DIR / "current_artifacts.json"


def _load_manifest() -> dict[str, Any]:
    payload: dict[str, Any] = json.loads(_MANIFEST_PATH.read_text(encoding="utf-8"))
    return payload


def _assert_close_vector(
    actual: list[float],
    expected: list[float],
    *,
    atol: float,
    rtol: float,
    label: str,
) -> None:
    if len(actual) != len(expected):
        raise AssertionError(f"{label}: length {len(actual)} != {len(expected)}")
    arr_actual = np.asarray(actual, dtype=np.float32)
    arr_expected = np.asarray(expected, dtype=np.float32)
    if not np.all(np.isfinite(arr_actual)):
        raise AssertionError(f"{label}: non-finite values in actual output")
    if not np.all(np.isfinite(arr_expected)):
        raise AssertionError(f"{label}: non-finite values in expected golden")
    np.testing.assert_allclose(arr_actual, arr_expected, atol=atol, rtol=rtol, err_msg=label)


def _quat_rotate_inverse_numpy(q_xyzw: np.ndarray, vec: np.ndarray) -> np.ndarray:
    qx, qy, qz, qw = q_xyzw
    q_vec = np.array([qx, qy, qz], dtype=np.float64)
    t = 2.0 * np.cross(q_vec, vec)
    result: np.ndarray = np.asarray(vec - qw * t + np.cross(q_vec, t), dtype=np.float64)
    return result


def test_baseline_manifest_matches_shipped_artifacts() -> None:
    manifest = _load_manifest()
    current_manifest: dict[str, Any] = json.loads(_CURRENT_ARTIFACTS_PATH.read_text(encoding="utf-8"))
    current_by_rel = {str(item["artifact"]): item for item in current_manifest["artifacts"]}

    assert manifest["oracle_source"] == "python_reference_ort_v2"
    assert manifest["ue_cpp_golden_recorded"] is False
    artifacts = manifest["artifacts"]
    assert isinstance(artifacts, list) and len(artifacts) >= 3

    for entry in artifacts:
        rel = str(entry["artifact"])
        path = _REPO / rel
        assert path.is_file(), f"missing baseline artifact: {rel}"
        raw = path.read_bytes()
        current_entry = current_by_rel[rel]
        assert len(raw) == int(current_entry["bytes"]), f"{rel}: current E2E byte size drift"
        assert hashlib.sha256(raw).hexdigest() == str(current_entry["sha256"]), f"{rel}: current E2E sha256 drift"
        assert str(entry["sha256"]) != str(current_entry["sha256"]), (
            f"{rel}: frozen legacy manifest hash should remain distinct from E2E hash"
        )

        artifact = PolicyArtifact.read(path)
        assert artifact.frame_layout and artifact.output_layout
        assert sum(slot.width for slot in artifact.frame_layout) == int(current_entry["frame_width"])
        assert artifact.task_id == str(entry["task_id"])
        assert artifact.robot_id == str(entry["robot_id"])
        assert dict(artifact.observation_plan.group_widths) == dict(entry["obs_width"])
        assert artifact.action_plan.policy_width == int(entry["policy_width"])
        assert list(artifact.action_plan.command_fields) == list(entry["command_fields"])
        assert len(artifact.robot_runtime.actuators) == int(entry["actuator_count"])
        assert artifact.timing.to_json() == dict(entry["timing"])
        assert entry["local_checkpoint_status"] == "unverified_outside_git"
        assert (_BASELINE_DIR / str(entry["case_file"])).is_file()


@pytest.mark.parametrize(
    "case_file",
    [
        "da_phantomx_flatwalk.json",
        "phantomx_continuous_smooth.json",
        "cartpole_controller.json",
    ],
)
def test_frozen_multistep_golden_matches_reference_runner(case_file: str) -> None:
    payload: dict[str, Any] = json.loads((_BASELINE_DIR / case_file).read_text(encoding="utf-8"))
    tolerance = float(payload["tolerance"])
    artifact = PolicyArtifact.read(_REPO / str(payload["artifact"]))
    runner = ReferencePolicyRunner(artifact)
    runner.reset()

    assert payload["oracle_source"] == "python_reference_ort_v2"
    steps = payload["steps"]
    assert isinstance(steps, list) and len(steps) >= 4
    prev_elapsed: float | None = None

    for idx, step in enumerate(steps):
        if "episode_elapsed_s" in step:
            elapsed = float(step["episode_elapsed_s"])
            if prev_elapsed is not None and not bool(step["history_reset"]) and "control_frame_dt" in step:
                expected_elapsed = prev_elapsed + float(step["control_frame_dt"])
                assert math.isclose(elapsed, expected_elapsed, abs_tol=1e-9), (
                    f"{case_file}[{idx}:{step['label']}]: elapsed {elapsed} != {expected_elapsed}"
                )
            prev_elapsed = elapsed
        result = runner.step(
            {k: torch.tensor([v], dtype=torch.float32) for k, v in step["raw_state"].items()},
            {k: torch.tensor([v], dtype=torch.float32) for k, v in step["commands"].items()},
            control_frame_dt=float(step["control_frame_dt"]) if "control_frame_dt" in step else None,
            episode_elapsed_s=float(step["episode_elapsed_s"]) if "episode_elapsed_s" in step else None,
            reset_history=bool(step["history_reset"]),
            previous_action=(
                torch.tensor([step["previous_action"]], dtype=torch.float32) if "previous_action" in step else None
            ),
        )
        action = result["action"].detach().cpu().reshape(-1).numpy().astype(np.float32).tolist()
        targets = flatten_command_targets(result, artifact.action_plan.command_fields)

        prefix = f"{case_file}[{idx}:{step['label']}]"
        _assert_close_vector(action, step["expected_action"], atol=tolerance, rtol=tolerance, label=f"{prefix}.action")
        _assert_close_vector(
            targets, step["expected_targets"], atol=tolerance, rtol=tolerance, label=f"{prefix}.targets"
        )


def test_independent_quaternion_and_gravity_oracles() -> None:
    plan = ObservationPlan(
        plan_version=1,
        state_requirements=("pose", "vel"),
        ops=(
            PlanOp(op="select", inputs=(), output="pose_slot", width=7, params={"field": "pose"}),
            PlanOp(op="select", inputs=(), output="vel_slot", width=3, params={"field": "vel"}),
            PlanOp(op="slice", inputs=("pose_slot",), output="quat", width=4, params={"start": 3, "width": 4}),
            PlanOp(
                op="projected_gravity", inputs=("quat",), output="g_body", width=3, params={"gravity": (0.0, 0.0, -1.0)}
            ),
            PlanOp(op="rotate_inverse", inputs=("quat", "vel_slot"), output="v_body", width=3, params={}),
        ),
        groups={"policy": ("g_body", "v_body")},
        group_widths={"policy": 6},
    )
    executor = PlanExecutor(plan)

    raw_q = np.array([0.13, -0.27, 0.41, 0.86], dtype=np.float64)
    q = raw_q / np.linalg.norm(raw_q)
    vel = np.array([1.25, -0.75, 0.40], dtype=np.float64)
    gravity = np.array([0.0, 0.0, -1.0], dtype=np.float64)

    expected_g = _quat_rotate_inverse_numpy(q, gravity)
    expected_v = _quat_rotate_inverse_numpy(q, vel)
    assert math.isclose(float(np.linalg.norm(expected_g)), 1.0, abs_tol=1e-12)

    outputs = []
    for sign in (1.0, -1.0):
        pose = [0.0, 0.0, 0.2, *(sign * q).tolist()]
        groups = executor.execute(
            PlanInputs(
                raw_state={
                    "pose": torch.tensor([pose], dtype=torch.float32),
                    "vel": torch.tensor([vel.tolist()], dtype=torch.float32),
                },
                commands={},
            )
        )
        out = groups["policy"].detach().cpu().reshape(-1).numpy()
        np.testing.assert_allclose(out[:3], expected_g.astype(np.float32), atol=1e-5, rtol=1e-5)
        np.testing.assert_allclose(out[3:], expected_v.astype(np.float32), atol=1e-5, rtol=1e-5)
        assert math.isclose(float(np.linalg.norm(out[:3])), 1.0, abs_tol=1e-5)
        outputs.append(out)

    np.testing.assert_allclose(outputs[0], outputs[1], atol=1e-6, rtol=1e-6)


@pytest.mark.parametrize("elapsed_s", [9999.999, 10000.0, 10000.001, 10000.571428571])
def test_independent_long_horizon_phase_clock_oracle(elapsed_s: float) -> None:
    freq_hz = 1.75
    plan = ObservationPlan(
        plan_version=1,
        state_requirements=(),
        ops=(PlanOp(op="phase_clock", inputs=(), output="phase", width=2, params={"frequency_hz": freq_hz}),),
        groups={"policy": ("phase",)},
        group_widths={"policy": 2},
    )
    executor = PlanExecutor(plan)
    out = (
        executor.execute(
            PlanInputs(
                raw_state={},
                commands={},
                episode_elapsed_s=torch.tensor([[elapsed_s]], dtype=torch.float64),
            )
        )["policy"]
        .detach()
        .cpu()
        .reshape(-1)
        .numpy()
    )

    cycles = math.fmod(elapsed_s * freq_hz, 1.0)
    angle = cycles * (2.0 * math.pi)
    expected = np.array([math.sin(angle), math.cos(angle)], dtype=np.float32)
    np.testing.assert_allclose(out, expected, atol=2e-5, rtol=2e-5)


def test_float32_elapsed_before_wrap_loses_precision_near_10000s() -> None:
    elapsed_s = 10000.001
    freq_hz = 1.75
    true_angle = math.fmod(elapsed_s * freq_hz, 1.0) * (2.0 * math.pi)
    f32_elapsed = float(np.float32(elapsed_s))
    f32_angle = math.fmod(f32_elapsed * freq_hz, 1.0) * (2.0 * math.pi)
    err = abs(math.sin(true_angle) - math.sin(f32_angle))
    assert err > 2.0e-5


def test_independent_mesh_origin_velocity_lever_arm_oracle() -> None:
    v_com = np.array([0.8, -0.3, 0.1], dtype=np.float64)
    omega = np.array([0.2, -0.5, 1.4], dtype=np.float64)
    origin_minus_com = np.array([0.06, -0.04, 0.09], dtype=np.float64)
    v_origin = v_com + np.cross(omega, origin_minus_com)
    np.testing.assert_allclose(v_origin, np.array([0.811, -0.234, 0.122]), atol=1e-12)
    assert not np.allclose(v_origin, v_com, atol=1e-2)


def test_parity_checker_rejects_swapped_columns_and_swapped_outputs() -> None:
    payload: dict[str, Any] = json.loads((_BASELINE_DIR / "da_phantomx_flatwalk.json").read_text(encoding="utf-8"))
    step0 = payload["steps"][0]
    expected_action: list[float] = list(step0["expected_action"])
    expected_targets: list[float] = list(step0["expected_targets"])
    tol = float(payload["tolerance"])

    swapped_cols = list(expected_targets)
    swapped_cols[0], swapped_cols[1] = swapped_cols[1], swapped_cols[0]
    with pytest.raises(AssertionError):
        _assert_close_vector(swapped_cols, expected_targets, atol=tol, rtol=tol, label="swapped_cols")

    with pytest.raises(AssertionError):
        _assert_close_vector(expected_action, expected_targets, atol=tol, rtol=tol, label="swapped_outputs")
