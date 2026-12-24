from __future__ import annotations

import math
from dataclasses import replace

import pytest
import torch

from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.mdp.lib import _cache, rewards
from tests.python.builders import build_step_context


def _euler_to_quat_xyzw(roll: float, pitch: float, yaw: float) -> list[float]:
    cr, sr = math.cos(roll * 0.5), math.sin(roll * 0.5)
    cp, sp = math.cos(pitch * 0.5), math.sin(pitch * 0.5)
    cy, sy = math.cos(yaw * 0.5), math.sin(yaw * 0.5)
    return [
        sr * cp * cy - cr * sp * sy,
        cr * sp * cy + sr * cp * sy,
        cr * cp * sy - sr * sp * cy,
        cr * cp * cy + sr * sp * sy,
    ]


def _resolved_bodies(*names: str) -> RobotEntityCfg:
    cfg = RobotEntityCfg(body_names=names, preserve_order=True)
    object.__setattr__(cfg, "_body_field_names", tuple(f"robot.body.{name}" for name in names))
    object.__setattr__(cfg, "_resolved", True)
    return cfg


def test_yaw_quat_ignores_pitch_and_roll() -> None:
    yaw = 0.7
    q_pitched = torch.tensor([_euler_to_quat_xyzw(0.25, -0.4, yaw)], dtype=torch.float32)
    q_pure = torch.tensor([_euler_to_quat_xyzw(0.0, 0.0, yaw)], dtype=torch.float32)
    extracted = _cache.yaw_quat(q_pitched)
    # Quaternions q and -q represent the same rotation.
    sign = torch.sign((extracted * q_pure).sum(dim=1, keepdim=True))
    torch.testing.assert_close(extracted * sign, q_pure, atol=1e-5, rtol=1e-5)

    # Zero-yaw degenerate fallback yields identity quaternion.
    q_fallback = _cache.yaw_quat(torch.tensor([[1.0, 0.0, 0.0, 0.0]], dtype=torch.float32))
    torch.testing.assert_close(q_fallback, torch.tensor([[0.0, 0.0, 0.0, 1.0]]), atol=1e-6, rtol=1e-6)


def test_track_lin_vel_xy_yaw_frame_and_ang_vel_z_world() -> None:
    root = _resolved_bodies("pelvis")
    yaw = math.pi / 2.0
    # Robot pitched strongly forward while yawed +90 deg; moving +1.0 m/s in world +Y == +1.0 m/s yaw-forward.
    pose = torch.tensor([[0.0, 0.0, 0.74, *_euler_to_quat_xyzw(0.0, 0.5, yaw)]], dtype=torch.float32)
    state = {
        "robot.body.pelvis.body_pose": pose,
        "robot.body.pelvis.body_linear_velocity": torch.tensor([[0.0, 1.0, 0.0]], dtype=torch.float32),
        "robot.body.pelvis.body_angular_velocity": torch.tensor([[0.3, -0.2, 0.6]], dtype=torch.float32),
        "velocity": torch.tensor([[1.0, 0.0, 0.6]], dtype=torch.float32),
    }
    ctx = build_step_context(rows=1, action_dim=4, raw_state=state, transition_state=state, transition_dt=0.02)
    lin_rew = rewards.track_lin_vel_xy_yaw_frame(ctx, entity=root, command_channel="velocity", std=0.5)
    ang_rew = rewards.track_ang_vel_z_world(ctx, entity=root, command_channel="velocity", std=0.5)
    torch.testing.assert_close(lin_rew, torch.tensor([1.0]), atol=1e-5, rtol=1e-5)
    torch.testing.assert_close(ang_rew, torch.tensor([1.0]), atol=1e-5, rtol=1e-5)


def test_biped_feet_air_time_single_stance_overstay_reset_and_gating() -> None:
    feet = _resolved_bodies("left_foot", "right_foot")
    term = rewards.BipedFeetAirTime(batch_size=3)

    # Step 1 (dt=0.25):
    # - slot 0: single stance (left contact, right air) with linear cmd -> 0.25
    # - slot 1: double stance with yaw-only cmd -> 0.0
    # - slot 2: double flight with linear cmd -> 0.0
    s1 = {
        "robot.body.left_foot.contact_force": torch.tensor([[5.0], [5.0], [0.0]]),
        "robot.body.right_foot.contact_force": torch.tensor([[0.0], [5.0], [0.0]]),
        "velocity": torch.tensor([[0.5, 0.0, 0.0], [0.0, 0.0, 0.8], [0.5, 0.0, 0.0]]),
    }
    ctx1 = build_step_context(rows=3, action_dim=4, raw_state=s1, transition_state=s1, transition_dt=0.25)
    r1 = term(ctx1, entity=feet, threshold_s=0.4, command_channel="velocity", command_threshold=0.1)
    torch.testing.assert_close(r1, torch.tensor([0.25, 0.0, 0.0]), atol=1e-5, rtol=1e-5)

    # Step 2 (dt=0.25): slot 0 reaches 0.50 -> clamped at threshold 0.40;
    # overstay_scale=2.0 subtracts 2.0 * (0.50 - 0.40) = 0.20 for slot 0 and 2 * 0.20 = 0.40 for slot 2.
    r2 = term(
        ctx1,
        entity=feet,
        threshold_s=0.4,
        command_channel="velocity",
        command_threshold=0.1,
        overstay_scale=2.0,
    )
    torch.testing.assert_close(r2, torch.tensor([0.2, 0.0, -0.4]), atol=1e-5, rtol=1e-5)

    # Zero command gates reward to zero even in single stance.
    s_stop = {
        "robot.body.left_foot.contact_force": torch.tensor([[5.0], [5.0], [5.0]]),
        "robot.body.right_foot.contact_force": torch.tensor([[0.0], [0.0], [0.0]]),
        "velocity": torch.zeros(3, 3),
    }
    ctx_stop = build_step_context(rows=3, action_dim=4, raw_state=s_stop, transition_state=s_stop, transition_dt=0.1)
    r_stop = term(ctx_stop, entity=feet, threshold_s=0.4, command_channel="velocity", command_threshold=0.1)
    torch.testing.assert_close(r_stop, torch.zeros(3), atol=1e-6, rtol=1e-6)

    # Reset slot 0 only; non-contiguous slot_ids update slot 0 and slot 2 independently.
    term.reset(torch.tensor([True, False, False]))
    s_sub = {
        "robot.body.left_foot.contact_force": torch.tensor([[5.0], [5.0]]),
        "robot.body.right_foot.contact_force": torch.tensor([[0.0], [0.0]]),
        "velocity": torch.tensor([[0.5, 0.0, 0.0], [0.5, 0.0, 0.0]]),
    }
    ctx_sub = replace(
        build_step_context(
            rows=2,
            action_dim=4,
            raw_state=s_sub,
            transition_state=s_sub,
            transition_dt=0.1,
        ),
        slot_ids=torch.tensor([0, 2]),
    )
    r_sub = term(ctx_sub, entity=feet, threshold_s=0.4, command_channel="velocity", command_threshold=0.1)
    torch.testing.assert_close(r_sub, torch.tensor([0.1, 0.2]), atol=1e-5, rtol=1e-5)


def test_feet_flight_and_lateral_distance_l2() -> None:
    root = _resolved_bodies("pelvis")
    feet = _resolved_bodies("left_foot", "right_foot")
    yaw = math.pi / 2.0
    # Yawed +90 deg: robot +Y (left) points along world -X.
    # Slot 0: left foot is 0.25m left of right foot (exact match to target=0.25).
    # Slot 1: crossed feet (left foot is 0.15m right of right foot -> error = -0.40 -> 0.16).
    state = {
        "robot.body.pelvis.body_pose": torch.tensor(
            [
                [0.0, 0.0, 0.74, *_euler_to_quat_xyzw(0.0, 0.0, yaw)],
                [0.0, 0.0, 0.74, *_euler_to_quat_xyzw(0.0, 0.0, yaw)],
            ],
            dtype=torch.float32,
        ),
        "robot.body.left_foot.body_pose": torch.tensor(
            [[0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0], [0.4, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]],
            dtype=torch.float32,
        ),
        "robot.body.right_foot.body_pose": torch.tensor(
            [[0.25, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0], [0.25, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0]],
            dtype=torch.float32,
        ),
        "robot.body.left_foot.contact_force": torch.tensor([[0.0], [2.0]]),
        "robot.body.right_foot.contact_force": torch.tensor([[0.0], [0.0]]),
    }
    ctx = build_step_context(rows=2, action_dim=4, raw_state=state, transition_state=state, transition_dt=0.02)
    flight = rewards.feet_flight(ctx, entity=feet, contact_threshold=0.25)
    lat = rewards.feet_lateral_distance_l2(ctx, root_entity=root, feet_entity=feet, target_distance_m=0.25)
    torch.testing.assert_close(flight, torch.tensor([1.0, 0.0]), atol=1e-6, rtol=1e-6)
    torch.testing.assert_close(lat, torch.tensor([0.0, 0.16]), atol=1e-5, rtol=1e-5)


def test_feet_air_time_terms_grow_buffers_when_last_slot_omitted() -> None:
    feet = _resolved_bodies("left_foot", "right_foot")
    state = {
        "robot.body.left_foot.contact_force": torch.zeros((3, 1)),
        "robot.body.right_foot.contact_force": torch.full((3, 1), 5.0),
        "velocity": torch.tensor([[0.5, 0.0, 0.0]] * 3),
    }
    ctx_partial = replace(
        build_step_context(rows=3, action_dim=4, raw_state=state, transition_state=state, transition_dt=0.2),
        slot_ids=torch.tensor([0, 1, 2]),
    )
    quad = rewards.FeetAirTime()
    biped = rewards.BipedFeetAirTime()
    quad(ctx_partial, entity=feet, threshold_s=0.1, command_channel="velocity")
    biped(ctx_partial, entity=feet, threshold_s=0.4, command_channel="velocity")

    # Reset arrives with full batch size 4 after step omitted slot 3 (e.g., transient slot fault).
    reset_mask = torch.tensor([True, False, False, True])
    quad.reset(reset_mask)
    biped.reset(reset_mask)

    assert quad._current_air_time is not None and quad._current_air_time.shape == (4, 2)
    assert quad._current_air_time[0, 0].item() == 0.0
    assert quad._current_air_time[1, 0].item() == pytest.approx(0.2)
    assert biped._current_air_time is not None and biped._current_air_time.shape == (4, 2)
    assert biped._current_air_time[0, 0].item() == 0.0
    assert biped._current_air_time[1, 0].item() == pytest.approx(0.2)
