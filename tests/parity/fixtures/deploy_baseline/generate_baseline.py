from __future__ import annotations

import argparse
import hashlib
import json
import math
import subprocess
from pathlib import Path
from typing import Any

import numpy as np
import torch

from kinegen.policy.artifact import PolicyArtifact
from kinegen.policy.reference import ReferencePolicyRunner

ROOT = Path(__file__).resolve().parents[4]
OUT = Path(__file__).resolve().parent
TOLERANCE = 2.0e-5

FLATWALK_REL = "engine/Plugins/UERLEngine/Content/Samples/PhantomX/DA_PhantomX_FlatWalk.onnx"
SMOOTH_REL = "engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.onnx"
CARTPOLE_REL = "tests/parity/cases/controller/cartpole_controller.onnx"


def _git_head_sha() -> str:
    return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()


def flatten_command_targets(
    result: dict[str, torch.Tensor] | Any,
    command_fields: tuple[str, ...],
) -> list[float]:
    values: list[float] = []
    for field in command_fields:
        values.extend(result[field].detach().cpu().reshape(-1).numpy().astype(np.float32).tolist())
    return values


def _unit_quat(qx: float, qy: float, qz: float, qw: float) -> list[float]:
    norm = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
    return [qx / norm, qy / norm, qz / norm, qw / norm]


def _select_widths(artifact: PolicyArtifact) -> dict[str, int]:
    widths: dict[str, int] = {}
    for op in artifact.observation_plan.ops:
        if op.op == "select":
            field = str(op.params["field"])
            widths[field] = int(op.width)
    return widths


def _build_phantomx_state(
    artifact: PolicyArtifact,
    *,
    step_idx: int,
    quat: list[float],
    lin_vel: list[float],
    ang_vel: list[float],
    joint_scale: float,
    contact_bias: float,
) -> dict[str, list[float]]:
    widths = _select_widths(artifact)
    state: dict[str, list[float]] = {}
    joint_idx = 0
    for field, width in widths.items():
        if field.endswith(".body_pose"):
            state[field] = [0.05 * step_idx, -0.03 * step_idx, 0.18 + 0.01 * step_idx, *quat]
        elif field.endswith(".body_linear_velocity"):
            state[field] = list(lin_vel)
        elif field.endswith(".body_angular_velocity"):
            state[field] = list(ang_vel)
        elif field.endswith(".terrain_height"):
            state[field] = [round(-0.02 + 0.0015 * ((i + step_idx) % 7), 6) for i in range(width)]
        elif field.endswith(".ground_clearance"):
            state[field] = [0.16 + 0.005 * step_idx]
        elif field.endswith(".contact_force"):
            state[field] = [max(0.0, contact_bias + 1.5 * ((step_idx + len(field)) % 4))]
        elif field.endswith(".contact"):
            state[field] = [1.0 if (step_idx + len(field)) % 2 == 0 else 0.0]
        elif field.endswith(".joint_position"):
            joint_idx += 1
            state[field] = [round(joint_scale * math.sin(0.37 * joint_idx + 0.41 * step_idx), 6)]
        elif field.endswith(".joint_velocity"):
            state[field] = [round(0.45 * math.cos(0.29 * joint_idx - 0.33 * step_idx), 6)]
        else:
            state[field] = [0.0] * width
    return state


def _record_steps(
    artifact_rel: str,
    step_specs: list[dict[str, Any]],
    *,
    generated_from_commit: str,
) -> dict[str, Any]:
    artifact = PolicyArtifact.read(ROOT / artifact_rel)
    runner = ReferencePolicyRunner(artifact)
    runner.reset()
    recorded: list[dict[str, Any]] = []
    for spec in step_specs:
        raw_state = spec["raw_state"]
        commands = spec["commands"]
        dt = spec.get("control_frame_dt")
        elapsed = spec.get("episode_elapsed_s")
        reset_history = bool(spec.get("history_reset", False))
        prev_action = spec.get("previous_action")

        result = runner.step(
            {k: torch.tensor([v], dtype=torch.float32) for k, v in raw_state.items()},
            {k: torch.tensor([v], dtype=torch.float32) for k, v in commands.items()},
            control_frame_dt=float(dt) if dt is not None else None,
            episode_elapsed_s=float(elapsed) if elapsed is not None else None,
            reset_history=reset_history,
            previous_action=(torch.tensor([prev_action], dtype=torch.float32) if prev_action is not None else None),
        )
        obs = result["observation"].detach().cpu().reshape(-1).numpy().astype(np.float32).tolist()
        action = result["action"].detach().cpu().reshape(-1).numpy().astype(np.float32).tolist()
        targets = flatten_command_targets(result, artifact.action_plan.command_fields)

        entry: dict[str, Any] = {
            "label": spec["label"],
            "raw_state": raw_state,
            "commands": commands,
            "history_reset": reset_history,
            "expected_observation": obs,
            "expected_action": action,
            "expected_targets": targets,
        }
        if dt is not None:
            entry["control_frame_dt"] = float(dt)
        if elapsed is not None:
            entry["episode_elapsed_s"] = float(elapsed)
        if prev_action is not None:
            entry["previous_action"] = list(prev_action)
        recorded.append(entry)

    widths = _select_widths(artifact)
    raw_state_fields = [
        {"name": field, "width": int(widths[field])}
        for field in artifact.observation_plan.state_requirements
        if field in widths
    ]
    return {
        "oracle_source": "python_reference_ort_v2",
        "ue_cpp_golden_recorded": False,
        "generated_from_commit": generated_from_commit,
        "artifact": artifact_rel,
        "raw_state_fields": raw_state_fields,
        "tolerance": TOLERANCE,
        "steps": recorded,
    }


def _flatwalk_payload(generated_from_commit: str) -> dict[str, Any]:
    artifact = PolicyArtifact.read(ROOT / FLATWALK_REL)
    q0 = _unit_quat(0.08, -0.11, 0.19, 0.97)
    q0_neg = [-v for v in q0]
    q2 = _unit_quat(-0.14, 0.09, -0.25, 0.95)
    q3 = _unit_quat(0.03, 0.12, 0.05, 0.99)
    seeded_prev = [round(-0.45 + 0.055 * i, 6) for i in range(18)]

    specs = [
        {
            "label": "bootstrap_tilted",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=0,
                quat=q0,
                lin_vel=[0.35, -0.08, 0.02],
                ang_vel=[0.04, -0.05, 0.12],
                joint_scale=0.25,
                contact_bias=5.0,
            ),
            "commands": {"velocity": [0.40, 0.05, -0.10]},
            "control_frame_dt": 0.005,
            "episode_elapsed_s": 0.0,
            "history_reset": True,
        },
        {
            "label": "negated_quat_var_dt_0173",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=1,
                quat=q0_neg,
                lin_vel=[0.42, -0.04, -0.01],
                ang_vel=[-0.02, 0.06, 0.18],
                joint_scale=0.31,
                contact_bias=6.0,
            ),
            "commands": {"velocity": [0.55, -0.10, 0.20]},
            "control_frame_dt": 0.0173,
            "episode_elapsed_s": 0.0173,
            "history_reset": False,
        },
        {
            "label": "var_dt_035_asymmetric",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=2,
                quat=q2,
                lin_vel=[0.60, 0.12, -0.05],
                ang_vel=[0.11, -0.09, -0.22],
                joint_scale=0.42,
                contact_bias=3.5,
            ),
            "commands": {"velocity": [0.75, 0.15, -0.25]},
            "control_frame_dt": 0.035,
            "episode_elapsed_s": 0.0523,
            "history_reset": False,
        },
        {
            "label": "reset_pre_wrap_10000s",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=3,
                quat=q3,
                lin_vel=[0.20, 0.02, 0.01],
                ang_vel=[0.01, 0.02, 0.05],
                joint_scale=0.18,
                contact_bias=4.0,
            ),
            "commands": {"velocity": [0.30, 0.0, 0.10]},
            "control_frame_dt": 0.010,
            "episode_elapsed_s": 9999.999,
            "history_reset": True,
            "previous_action": seeded_prev,
        },
        {
            "label": "across_wrap_10000s",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=4,
                quat=q3,
                lin_vel=[0.22, 0.01, 0.0],
                ang_vel=[0.02, 0.01, 0.04],
                joint_scale=0.20,
                contact_bias=4.5,
            ),
            "commands": {"velocity": [0.30, 0.0, 0.10]},
            "control_frame_dt": 0.005,
            "episode_elapsed_s": 10000.004,
            "history_reset": False,
        },
        {
            "label": "post_wrap_var_dt_020",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=5,
                quat=q0,
                lin_vel=[0.15, -0.05, 0.0],
                ang_vel=[-0.03, 0.04, 0.02],
                joint_scale=0.22,
                contact_bias=5.5,
            ),
            "commands": {"velocity": [0.25, -0.05, 0.0]},
            "control_frame_dt": 0.020,
            "episode_elapsed_s": 10000.024,
            "history_reset": False,
        },
        {
            "label": "zero_command_stop",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=6,
                quat=_unit_quat(0.0, 0.0, 0.0, 1.0),
                lin_vel=[0.01, 0.0, 0.0],
                ang_vel=[0.0, 0.0, 0.0],
                joint_scale=0.10,
                contact_bias=7.0,
            ),
            "commands": {"velocity": [0.0, 0.0, 0.0]},
            "control_frame_dt": 0.005,
            "episode_elapsed_s": 10000.029,
            "history_reset": False,
        },
    ]
    return _record_steps(FLATWALK_REL, specs, generated_from_commit=generated_from_commit)


def _smooth_payload(generated_from_commit: str) -> dict[str, Any]:
    artifact = PolicyArtifact.read(ROOT / SMOOTH_REL)
    q0 = _unit_quat(0.05, -0.09, 0.14, 0.98)
    q0_neg = [-v for v in q0]
    q2 = _unit_quat(-0.10, 0.07, -0.18, 0.97)
    seeded_prev = [round(0.35 - 0.04 * i, 6) for i in range(18)]

    specs = [
        {
            "label": "bootstrap",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=0,
                quat=q0,
                lin_vel=[0.30, 0.02, 0.0],
                ang_vel=[0.02, -0.03, 0.08],
                joint_scale=0.20,
                contact_bias=4.0,
            ),
            "commands": {"velocity": [0.45, 0.0, 0.05]},
            "history_reset": True,
        },
        {
            "label": "negated_quat_continuity",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=1,
                quat=q0_neg,
                lin_vel=[0.38, -0.06, 0.01],
                ang_vel=[-0.04, 0.05, 0.14],
                joint_scale=0.28,
                contact_bias=6.5,
            ),
            "commands": {"velocity": [0.50, -0.12, 0.15]},
            "history_reset": False,
        },
        {
            "label": "reset_with_seeded_history",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=2,
                quat=q2,
                lin_vel=[0.52, 0.10, -0.03],
                ang_vel=[0.08, -0.07, -0.16],
                joint_scale=0.35,
                contact_bias=2.0,
            ),
            "commands": {"velocity": [0.65, 0.10, -0.20]},
            "history_reset": True,
            "previous_action": seeded_prev,
        },
        {
            "label": "post_reset_step",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=3,
                quat=q0,
                lin_vel=[0.25, 0.04, 0.0],
                ang_vel=[0.01, 0.02, -0.05],
                joint_scale=0.16,
                contact_bias=5.0,
            ),
            "commands": {"velocity": [0.20, 0.05, 0.0]},
            "history_reset": False,
        },
        {
            "label": "idle_command",
            "raw_state": _build_phantomx_state(
                artifact,
                step_idx=4,
                quat=_unit_quat(0.0, 0.0, 0.0, 1.0),
                lin_vel=[0.0, 0.0, 0.0],
                ang_vel=[0.0, 0.0, 0.0],
                joint_scale=0.08,
                contact_bias=8.0,
            ),
            "commands": {"velocity": [0.0, 0.0, 0.0]},
            "history_reset": False,
        },
    ]
    return _record_steps(SMOOTH_REL, specs, generated_from_commit=generated_from_commit)


def _cartpole_payload(generated_from_commit: str) -> dict[str, Any]:
    specs = [
        {
            "label": "bootstrap_positive_angle",
            "raw_state": {
                "robot.joint.cart.joint_position": [0.12],
                "robot.joint.pole.joint_position": [0.08],
            },
            "commands": {"velocity": [0.25]},
            "history_reset": True,
        },
        {
            "label": "negative_angle",
            "raw_state": {
                "robot.joint.cart.joint_position": [-0.18],
                "robot.joint.pole.joint_position": [-0.14],
            },
            "commands": {"velocity": [-0.30]},
            "history_reset": False,
        },
        {
            "label": "reset_extreme_command",
            "raw_state": {
                "robot.joint.cart.joint_position": [0.45],
                "robot.joint.pole.joint_position": [0.22],
            },
            "commands": {"velocity": [0.80]},
            "history_reset": True,
        },
        {
            "label": "near_zero",
            "raw_state": {
                "robot.joint.cart.joint_position": [0.01],
                "robot.joint.pole.joint_position": [-0.02],
            },
            "commands": {"velocity": [0.0]},
            "history_reset": False,
        },
    ]
    return _record_steps(CARTPOLE_REL, specs, generated_from_commit=generated_from_commit)


def _artifact_record(rel: str, *, case_file: str, role: str) -> dict[str, Any]:
    path = ROOT / rel
    raw = path.read_bytes()
    artifact = PolicyArtifact.read(path)
    return {
        "artifact": rel,
        "case_file": case_file,
        "role": role,
        "bytes": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
        "task_id": artifact.task_id,
        "robot_id": artifact.robot_id,
        "obs_width": dict(artifact.observation_plan.group_widths),
        "policy_width": artifact.action_plan.policy_width,
        "command_fields": list(artifact.action_plan.command_fields),
        "actuator_count": len(artifact.robot_runtime.actuators),
        "target_modes": sorted({a.target_mode for a in artifact.robot_runtime.actuators}),
        "timing": artifact.timing.to_json(),
        "checkpoint_tracked_in_repo": False,
        "local_checkpoint_status": "unverified_outside_git",
    }


def build_all(*, generated_from_commit: str) -> dict[str, dict[str, Any]]:
    manifest = {
        "oracle_source": "python_reference_ort_v2",
        "ue_cpp_golden_recorded": False,
        "generated_from_commit": generated_from_commit,
        "tolerance": {"atol": TOLERANCE, "rtol": TOLERANCE},
        "artifacts": [
            _artifact_record(FLATWALK_REL, case_file="da_phantomx_flatwalk.json", role="shipped_phantomx_dt_phase"),
            _artifact_record(SMOOTH_REL, case_file="phantomx_continuous_smooth.json", role="shipped_phantomx_no_dt"),
            _artifact_record(
                CARTPOLE_REL,
                case_file="cartpole_controller.json",
                role="minimal_single_actuator_position_fixture",
            ),
        ],
    }
    return {
        "manifest.json": manifest,
        "da_phantomx_flatwalk.json": _flatwalk_payload(generated_from_commit),
        "phantomx_continuous_smooth.json": _smooth_payload(generated_from_commit),
        "cartpole_controller.json": _cartpole_payload(generated_from_commit),
    }


def _check_frozen_baseline() -> int:
    manifest_path = OUT / "manifest.json"
    current_path = OUT / "current_artifacts.json"
    for required in (manifest_path, current_path):
        if not required.is_file():
            raise SystemExit(f"missing baseline file: {required}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    for entry in manifest.get("artifacts", []):
        case_path = OUT / str(entry["case_file"])
        if not case_path.is_file():
            raise SystemExit(f"missing baseline case: {case_path}")
        case_payload = json.loads(case_path.read_text(encoding="utf-8"))
        for idx, step in enumerate(case_payload.get("steps", [])):
            for key in ("expected_action", "expected_targets"):
                values = step.get(key)
                if not isinstance(values, list) or not all(math.isfinite(float(v)) for v in values):
                    raise SystemExit(f"non-finite or invalid golden: {case_path} step[{idx}].{key}")
    current_manifest = json.loads(current_path.read_text(encoding="utf-8"))
    for entry in current_manifest.get("artifacts", []):
        artifact_path = ROOT / str(entry["artifact"])
        if not artifact_path.is_file():
            raise SystemExit(f"missing artifact: {artifact_path}")
        raw = artifact_path.read_bytes()
        if len(raw) != int(entry["bytes"]) or hashlib.sha256(raw).hexdigest() != str(entry["sha256"]):
            raise SystemExit(f"current artifact manifest drift: {artifact_path}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify frozen deploy baseline golden corpus.")
    parser.add_argument(
        "--check", action="store_true", help="Verify frozen baseline fixtures and current E2E artifact manifest."
    )
    parser.add_argument(
        "--allow-overwrite-frozen",
        action="store_true",
        help="Explicitly regenerate frozen legacy baseline files (only run on a legacy baseline commit).",
    )
    args = parser.parse_args(argv)

    OUT.mkdir(parents=True, exist_ok=True)
    if args.check:
        return _check_frozen_baseline()

    if not args.allow_overwrite_frozen:
        raise SystemExit(
            "Refusing to overwrite frozen legacy golden fixtures. "
            "Pass --check to verify or --allow-overwrite-frozen on a legacy baseline checkout."
        )

    head_sha = _git_head_sha()
    outputs = build_all(generated_from_commit=head_sha)
    for name, payload in outputs.items():
        (OUT / name).write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
