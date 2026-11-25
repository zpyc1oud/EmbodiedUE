"""Task-agnostic reward term functions.

Unlike observation operators, reward terms are **not** constrained to the
cross-language operator set: they may use arbitrary PyTorch math. They never
enter the deploy/export path, so there is no parity corpus for these functions.
"""

from __future__ import annotations

import math
from collections.abc import Mapping
from typing import cast

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.direct.types import StepContext, TerminationResult
from uerl.errors import ConfigError


def track_lin_vel_xy(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    std: float,
) -> torch.Tensor:
    """Exponential planar velocity tracking error in the body frame."""

    if std <= 0.0:
        raise ConfigError(
            f"track_lin_vel_xy std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    pose = _body_pose(ctx.transition_state, entity)
    world_vel = _concat_fields(ctx.transition_state, entity.body_field_names, "body_linear_velocity")
    body_vel = _quat_rotate_inverse(pose[:, 3:7], world_vel[:, :3])
    command = _command_tensor(ctx, command_channel)
    error = (body_vel[:, :2] - command[:, :2]).pow(2).sum(dim=1)
    return torch.exp(-error / (std * std))


def track_ang_vel_z(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    std: float,
) -> torch.Tensor:
    """Exponential yaw angular-velocity tracking error in the body frame."""

    if std <= 0.0:
        raise ConfigError(
            f"track_ang_vel_z std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    pose = _body_pose(ctx.transition_state, entity)
    world_ang_vel = _concat_fields(
        ctx.transition_state, entity.body_field_names, "body_angular_velocity"
    )
    body_ang_vel = _quat_rotate_inverse(pose[:, 3:7], world_ang_vel[:, :3])
    command = _command_tensor(ctx, command_channel)
    error = (body_ang_vel[:, 2] - command[:, 2]).square()
    return torch.exp(-error / (std * std))


def lin_vel_z_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Squared vertical linear velocity in the body frame (Isaac Lab ``lin_vel_z_l2``)."""

    pose = _body_pose(ctx.transition_state, entity)
    world_vel = _concat_fields(ctx.transition_state, entity.body_field_names, "body_linear_velocity")
    body_vel = _quat_rotate_inverse(pose[:, 3:7], world_vel[:, :3])
    return body_vel[:, 2].square()


def ang_vel_xy_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of squared body-frame roll/pitch angular velocities (Isaac Lab ``ang_vel_xy_l2``)."""

    pose = _body_pose(ctx.transition_state, entity)
    world_ang_vel = _concat_fields(
        ctx.transition_state, entity.body_field_names, "body_angular_velocity"
    )
    body_ang_vel = _quat_rotate_inverse(pose[:, 3:7], world_ang_vel[:, :3])
    return body_ang_vel[:, :2].square().sum(dim=1)


def joint_vel_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of squared joint velocities for the selected joints (Isaac Lab ``joint_vel_l2``)."""

    velocities = _concat_fields(ctx.transition_state, entity.joint_field_names, "joint_velocity")
    return velocities.square().sum(dim=1)


def joint_acc_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of squared finite-difference joint accelerations (Isaac Lab ``joint_acc_l2``)."""

    curr_vel = _concat_fields(ctx.transition_state, entity.joint_field_names, "joint_velocity")
    prev_vel = _concat_fields(ctx.raw_state, entity.joint_field_names, "joint_velocity")
    dt = max(float(ctx.transition_dt) if ctx.transition_dt is not None else 0.02, 1.0e-3)
    acc = (curr_vel - prev_vel) / dt
    return acc.square().sum(dim=1)


def joint_torque_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of squared applied joint torques for the selected joints."""

    torques = _concat_fields(ctx.transition_state, entity.joint_field_names, "applied_torque")
    return torques.pow(2).sum(dim=1)


def action_rate_l2(ctx: StepContext) -> torch.Tensor:
    """Sum of squared changes between consecutive policy actions (Isaac Lab ``action_rate_l2``).

    Exploration noise changes every decision independently of its interval, so
    the change is not divided by time; a ``rate`` reward term already scales it
    by the completed control interval.
    """

    return (ctx.policy_actions - ctx.previous_policy_actions).square().sum(dim=1)


def flat_orientation_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """L2 of the body-frame projected gravity xy components (flat = 0)."""

    pose = _body_pose(ctx.transition_state, entity)
    gravity_world = pose.new_tensor([0.0, 0.0, -1.0]).expand(pose.shape[0], 3)
    projected = _quat_rotate_inverse(pose[:, 3:7], gravity_world)
    return projected[:, :2].pow(2).sum(dim=1)


def is_alive(ctx: StepContext, *, terminations: TerminationResult) -> torch.Tensor:
    """1 where the row is not physically terminated (timeout still counts as alive)."""

    del ctx
    return (~terminations.terminated).to(dtype=torch.float32)


def is_terminated(ctx: StepContext, *, terminations: TerminationResult) -> torch.Tensor:
    """1 on physical termination rows (excludes pure timeout)."""

    del ctx
    return terminations.terminated.to(dtype=torch.float32)


def joint_pos_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of squared joint positions for the selected joints."""

    positions = _concat_fields(ctx.transition_state, entity.joint_field_names, "joint_position")
    return positions.pow(2).sum(dim=1)


def joint_vel_l1(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    """Sum of absolute joint velocities for the selected joints."""

    velocities = _concat_fields(ctx.transition_state, entity.joint_field_names, "joint_velocity")
    return velocities.abs().sum(dim=1)


class FeetAirTime:
    """Isaac Lab ``feet_air_time``: reward rhythmic foot lift and touchdown while moving.

    Tracks physical airborne seconds per foot across steps so variable-dt
    control intervals integrate exact physical time. Touchdowns shorter than
    ``threshold_s`` are penalized (discouraging high-frequency micro-bouncing),
    while clean swings up to ``max_air_time_s`` are rewarded.
    """

    def __init__(self) -> None:
        self._air_time: torch.Tensor | None = None
        self._prev_contact: torch.Tensor | None = None

    def reset(self, mask: torch.Tensor) -> None:
        if self._air_time is None or self._prev_contact is None:
            return
        local_mask = mask.to(device=self._air_time.device, dtype=torch.bool)
        if local_mask.shape[0] <= self._air_time.shape[0]:
            self._air_time[: local_mask.shape[0]][local_mask] = 0.0
            self._prev_contact[: local_mask.shape[0]][local_mask] = True

    def __call__(
        self,
        ctx: StepContext,
        *,
        entity: RobotEntityCfg,
        command_channel: str,
        threshold_s: float = 0.14,
        max_air_time_s: float = 0.45,
        moving_threshold: float = 0.05,
        contact_semantic: str = "contact_force",
        contact_threshold: float = 0.25,
        positive_only: bool = True,
    ) -> torch.Tensor:
        if threshold_s < 0.0 or max_air_time_s <= threshold_s:
            raise ConfigError(
                f"FeetAirTime requires 0 <= threshold_s < max_air_time_s, got {threshold_s}, {max_air_time_s}",
                code="CONFIG_OUT_OF_RANGE",
                path="feet_air_time",
            )
        cache_key = ("feet_air_time", id(self), entity.body_field_names, contact_semantic)
        cached = ctx._cache.get(cache_key)
        if cached is not None:
            return cast(torch.Tensor, cached)

        contact = _concat_fields(ctx.transition_state, entity.body_field_names, contact_semantic) > contact_threshold
        rows, num_feet = contact.shape
        device = contact.device
        dt = float(ctx.transition_dt) if ctx.transition_dt is not None else 0.0

        use_slot_ids = ctx.slot_ids is not None and not ctx._all_slots_contiguous
        if use_slot_ids:
            assert ctx.slot_ids is not None
            slot_ids = ctx.slot_ids.to(device=device, dtype=torch.long)
            needed_slots = int(slot_ids.max().item()) + 1 if rows > 0 else 0
        else:
            slot_ids = None
            needed_slots = rows

        if (
            self._air_time is None
            or self._prev_contact is None
            or self._air_time.device != device
            or self._air_time.shape[1] != num_feet
        ):
            self._air_time = torch.zeros((needed_slots, num_feet), dtype=torch.float32, device=device)
            self._prev_contact = torch.ones((needed_slots, num_feet), dtype=torch.bool, device=device)
        elif needed_slots > self._air_time.shape[0]:
            extra = needed_slots - self._air_time.shape[0]
            self._air_time = torch.cat(
                (self._air_time, torch.zeros((extra, num_feet), dtype=torch.float32, device=device)), dim=0
            )
            self._prev_contact = torch.cat(
                (self._prev_contact, torch.ones((extra, num_feet), dtype=torch.bool, device=device)), dim=0
            )

        if slot_ids is not None:
            air_time = self._air_time[slot_ids]
            prev_contact = self._prev_contact[slot_ids]
        else:
            air_time = self._air_time[:rows]
            prev_contact = self._prev_contact[:rows]

        fresh = ctx.episode_steps.to(device=device).eq(1).unsqueeze(1)
        air_time = torch.where(fresh, torch.zeros_like(air_time), air_time)
        prev_contact = torch.where(fresh, contact, prev_contact)

        first_contact = contact & (~prev_contact) & (air_time > 0.0)
        delta_air = air_time.clamp(max=max_air_time_s) - threshold_s
        if positive_only:
            delta_air = delta_air.clamp_min(0.0)
        per_foot = delta_air * first_contact.to(dtype=torch.float32)

        command = _command_tensor(ctx, command_channel)
        cmd_speed = torch.linalg.vector_norm(command[:, :2], dim=1)
        if command.shape[1] >= 3:
            cmd_speed = cmd_speed + 0.25 * command[:, 2].abs()
        moving = (cmd_speed > moving_threshold).to(dtype=torch.float32)
        reward = cast(torch.Tensor, per_foot.sum(dim=1) * moving)

        next_air_time = torch.where(contact, torch.zeros_like(air_time), air_time + dt)
        if slot_ids is not None:
            self._air_time[slot_ids] = next_air_time
            self._prev_contact[slot_ids] = contact
        else:
            self._air_time[:rows] = next_air_time
            self._prev_contact[:rows] = contact

        ctx._cache[cache_key] = reward
        return reward


def gait_phase_contact(
    ctx: StepContext,
    *,
    group_a: RobotEntityCfg,
    group_b: RobotEntityCfg,
    command_channel: str,
    frequency_hz: float,
    contact_semantic: str = "contact_force",
    contact_threshold: float = 0.25,
    moving_threshold: float = 0.05,
    deadzone: float = 0.15,
) -> torch.Tensor:
    """Reward alternating tripod stance/swing consistency with ``phase_clock(frequency_hz)``."""

    if not math.isfinite(frequency_hz) or frequency_hz <= 0.0:
        raise ConfigError(
            f"gait_phase_contact frequency_hz must be finite and positive, got {frequency_hz}",
            code="CONFIG_OUT_OF_RANGE",
            path="gait_phase_contact.frequency_hz",
        )
    c_a = _concat_fields(ctx.transition_state, group_a.body_field_names, contact_semantic) > contact_threshold
    c_b = _concat_fields(ctx.transition_state, group_b.body_field_names, contact_semantic) > contact_threshold
    a_contact = c_a.to(dtype=torch.float32).mean(dim=1)
    b_contact = c_b.to(dtype=torch.float32).mean(dim=1)

    rows = a_contact.shape[0]
    elapsed = (
        torch.zeros(rows, dtype=torch.float64, device=a_contact.device)
        if ctx.episode_elapsed_s is None
        else ctx.episode_elapsed_s.to(device=a_contact.device, dtype=torch.float64).reshape(rows)
    )
    cycles = torch.remainder(elapsed * float(frequency_hz), 1.0)
    sin_phi = torch.sin(cycles * (2.0 * math.pi)).to(dtype=torch.float32)

    swing_a_stance_b = 0.5 * ((1.0 - a_contact) + b_contact)
    stance_a_swing_b = 0.5 * (a_contact + (1.0 - b_contact))
    both_stance = 0.5 * (a_contact + b_contact)

    command = _command_tensor(ctx, command_channel)
    cmd_speed = torch.linalg.vector_norm(command[:, :2], dim=1)
    if command.shape[1] >= 3:
        cmd_speed = cmd_speed + 0.25 * command[:, 2].abs()
    moving = cmd_speed > moving_threshold

    moving_match = torch.where(
        sin_phi > deadzone,
        swing_a_stance_b,
        torch.where(sin_phi < -deadzone, stance_a_swing_b, torch.full_like(sin_phi, 0.5)),
    )
    return torch.where(moving, moving_match, both_stance)


def _quat_rotate_inverse(quat_xyzw: torch.Tensor, vector: torch.Tensor) -> torch.Tensor:
    """Rotate ``vector`` by the inverse of unit quaternion ``quat_xyzw`` (xyzw)."""

    xyz = quat_xyzw[:, :3]
    w = quat_xyzw[:, 3:4]
    return cast(
        torch.Tensor,
        vector * (2.0 * w.square() - 1.0)
        - 2.0 * w * torch.linalg.cross(xyz, vector, dim=1)
        + 2.0 * xyz * (xyz * vector).sum(dim=1, keepdim=True),
    )


def _command_tensor(ctx: StepContext, channel: str) -> torch.Tensor:
    if channel not in ctx.transition_state:
        raise ConfigError(
            f"missing command channel {channel!r} in transition_state",
            code="CONFIG_MISSING_FIELD",
            path=channel,
        )
    return ctx.transition_state[channel]


def _body_pose(state: Mapping[str, torch.Tensor], entity: RobotEntityCfg) -> torch.Tensor:
    return _concat_fields(state, entity.body_field_names, "body_pose")


def _concat_fields(
    state: Mapping[str, torch.Tensor],
    prefixes: tuple[str, ...],
    semantic: str,
) -> torch.Tensor:
    if not prefixes:
        raise ConfigError(
            f"entity resolved no targets for semantic {semantic!r}",
            code="CONFIG_OUT_OF_RANGE",
            path="entity",
        )
    tensors = []
    for prefix in prefixes:
        name = f"{prefix}.{semantic}"
        if name not in state:
            raise ConfigError(
                f"missing state field {name!r}",
                code="CONFIG_MISSING_FIELD",
                path=name,
            )
        value = state[name]
        tensors.append(value.reshape(value.shape[0], -1))
    return torch.cat(tensors, dim=1)


__all__ = [
    "FeetAirTime",
    "action_rate_l2",
    "ang_vel_xy_l2",
    "flat_orientation_l2",
    "gait_phase_contact",
    "is_alive",
    "is_terminated",
    "joint_acc_l2",
    "joint_pos_l2",
    "joint_torque_l2",
    "joint_vel_l1",
    "joint_vel_l2",
    "lin_vel_z_l2",
    "track_ang_vel_z",
    "track_lin_vel_xy",
]
