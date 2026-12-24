from __future__ import annotations

import math
from collections.abc import Sequence

import torch

from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from kinegen.core.direct.types import StepContext, TerminationResult
from kinegen.core.mdp.lib import _cache
from kinegen.errors import ConfigError


def track_lin_vel_xy(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    std: float,
) -> torch.Tensor:
    if std <= 0.0:
        raise ConfigError(
            f"track_lin_vel_xy std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    body_vel = _cache.body_lin_vel_b(ctx, entity)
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
    if std <= 0.0:
        raise ConfigError(
            f"track_ang_vel_z std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    body_ang_vel = _cache.body_ang_vel_b(ctx, entity)
    command = _command_tensor(ctx, command_channel)
    error = (body_ang_vel[:, 2] - command[:, 2]).square()
    return torch.exp(-error / (std * std))


def track_lin_vel_xy_yaw_frame(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    std: float,
) -> torch.Tensor:
    """Reward tracking planar linear velocity commands in the gravity-aligned yaw frame."""
    if std <= 0.0:
        raise ConfigError(
            f"track_lin_vel_xy_yaw_frame std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    vel_yaw = _cache.body_lin_vel_yaw(ctx, entity)
    command = _command_tensor(ctx, command_channel)
    error = (vel_yaw[:, :2] - command[:, :2]).pow(2).sum(dim=1)
    return torch.exp(-error / (std * std))


def track_ang_vel_z_world(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    std: float,
) -> torch.Tensor:
    """Reward tracking yaw angular velocity commands in the world frame."""
    if std <= 0.0:
        raise ConfigError(
            f"track_ang_vel_z_world std must be positive, got {std}",
            code="CONFIG_OUT_OF_RANGE",
            path="std",
        )
    ang_vel_w = _cache.body_ang_vel_w(ctx, entity)
    command = _command_tensor(ctx, command_channel)
    error = (ang_vel_w[:, 2] - command[:, 2]).square()
    return torch.exp(-error / (std * std))


def lin_vel_z_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    return _cache.body_lin_vel_b(ctx, entity)[:, 2].square()


def ang_vel_xy_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    return _cache.body_ang_vel_b(ctx, entity)[:, :2].square().sum(dim=1)


def joint_vel_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    velocities = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_velocity")
    return velocities.square().sum(dim=1)


def joint_acc_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    curr_vel = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_velocity")
    prev_vel = _cache.cached_state_fields(ctx, "raw", entity.joint_field_names, "joint_velocity")
    dt = max(float(ctx.transition_dt) if ctx.transition_dt is not None else 0.02, 1.0e-3)
    acc = (curr_vel - prev_vel) / dt
    return acc.square().sum(dim=1)


def joint_torque_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    if not entity.joint_field_names:
        raise ConfigError(
            "joint_torque_l2 requires an entity with at least one selected joint",
            code="CONFIG_OUT_OF_RANGE",
            path="entity",
        )
    first_torque_field = f"{entity.joint_field_names[0]}.applied_torque"
    if first_torque_field in ctx.transition_state:
        torques = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "applied_torque")
        return torques.pow(2).sum(dim=1)

    if ROBOT_ACTUATOR_TARGET_FIELD not in ctx.physical_command.values:
        raise ConfigError(
            f"joint_torque_l2 requires {first_torque_field!r} in transition_state or "
            f"{ROBOT_ACTUATOR_TARGET_FIELD!r} in physical_command",
            code="CONFIG_MISSING_FIELD",
            path="joint_torque_l2",
        )
    target_all = ctx.physical_command[ROBOT_ACTUATOR_TARGET_FIELD]
    actuator_indices = entity.joint_actuator_indices
    if any(idx is None for idx in actuator_indices):
        raise ConfigError(
            "joint_torque_l2 PD effort fallback requires all selected joints to be actuated",
            code="CONFIG_OUT_OF_RANGE",
            path="entity",
        )
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    velocities = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_velocity")
    index_tensor = torch.tensor(
        [int(idx) for idx in actuator_indices if idx is not None],
        dtype=torch.long,
        device=target_all.device,
    )
    targets = target_all.index_select(1, index_tensor).to(device=positions.device, dtype=positions.dtype)
    kp = positions.new_tensor(entity.joint_stiffness)
    kd = positions.new_tensor(entity.joint_damping)
    limit = positions.new_tensor(entity.joint_effort_limits)
    effort = kp * (targets - positions) - kd * velocities
    effort = torch.where(limit > 0.0, effort.clamp(-limit, limit), effort)
    return effort.square().sum(dim=1)


def action_l2(ctx: StepContext) -> torch.Tensor:
    return ctx.policy_actions.square().sum(dim=1)


def action_rate_l2(ctx: StepContext) -> torch.Tensor:
    return (ctx.policy_actions - ctx.previous_policy_actions).square().sum(dim=1)


def flat_orientation_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    projected = _cache.projected_gravity_b(ctx, entity)
    return projected[:, :2].pow(2).sum(dim=1)


def base_height_l2(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    target_height_m: float,
) -> torch.Tensor:
    if not math.isfinite(target_height_m) or target_height_m < 0.0:
        raise ConfigError(
            f"base_height_l2 target_height_m must be finite and non-negative, got {target_height_m}",
            code="CONFIG_OUT_OF_RANGE",
            path="target_height_m",
        )
    clearance = _cache.cached_state_fields(ctx, "transition", entity.body_field_names, "ground_clearance")[:, 0]
    return (clearance - float(target_height_m)).square()


def is_alive(ctx: StepContext, *, terminations: TerminationResult) -> torch.Tensor:
    del ctx
    return (~terminations.terminated).to(dtype=torch.float32)


def is_terminated(ctx: StepContext, *, terminations: TerminationResult) -> torch.Tensor:
    del ctx
    return terminations.terminated.to(dtype=torch.float32)


def is_terminated_term(
    ctx: StepContext,
    *,
    terminations: TerminationResult,
    term_name: str,
) -> torch.Tensor:
    del ctx
    mask = terminations.reason.get(term_name)
    if mask is None:
        raise ConfigError(
            f"unknown termination term {term_name!r}; available: {sorted(terminations.reason)!r}",
            code="CONFIG_MISSING_FIELD",
            path="term_name",
        )
    result: torch.Tensor = mask.to(dtype=torch.float32)
    return result


def joint_pos_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    return positions.pow(2).sum(dim=1)


def joint_deviation_l1(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    default_positions: Sequence[float] | None = None,
) -> torch.Tensor:
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    defaults = _default_positions_tensor(positions, entity, default_positions)
    return (positions - defaults).abs().sum(dim=1)


def joint_deviation_l2(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    default_positions: Sequence[float] | None = None,
) -> torch.Tensor:
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    defaults = _default_positions_tensor(positions, entity, default_positions)
    return (positions - defaults).square().sum(dim=1)


def joint_pos_limits(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    soft_limit_factor: float = 1.0,
) -> torch.Tensor:
    if not math.isfinite(soft_limit_factor) or not 0.0 < soft_limit_factor <= 1.0:
        raise ConfigError(
            f"joint_pos_limits soft_limit_factor must be in (0, 1], got {soft_limit_factor}",
            code="CONFIG_OUT_OF_RANGE",
            path="soft_limit_factor",
        )
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    penalty = torch.zeros(positions.shape[0], dtype=positions.dtype, device=positions.device)
    factor = float(soft_limit_factor)
    for col, (lower, upper) in enumerate(zip(entity.joint_lower_limits, entity.joint_upper_limits, strict=True)):
        if lower is None and upper is None:
            continue
        value = positions[:, col]
        if lower is not None and upper is not None:
            mid = 0.5 * (lower + upper)
            half = 0.5 * (upper - lower) * factor
            soft_low = mid - half
            soft_high = mid + half
            penalty = penalty + torch.relu(soft_low - value) + torch.relu(value - soft_high)
        elif lower is not None:
            penalty = penalty + torch.relu(lower - value)
        elif upper is not None:
            penalty = penalty + torch.relu(value - upper)
    return penalty


def undesired_contacts(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    threshold_n: float = 1.0,
    contact_semantic: str = "contact_force",
) -> torch.Tensor:
    if not math.isfinite(threshold_n) or threshold_n < 0.0:
        raise ConfigError(
            f"undesired_contacts threshold_n must be finite and non-negative, got {threshold_n}",
            code="CONFIG_OUT_OF_RANGE",
            path="threshold_n",
        )
    magnitudes = _body_contact_magnitudes(ctx, entity, contact_semantic)
    return (magnitudes > float(threshold_n)).to(dtype=torch.float32).sum(dim=1)


def stand_still_joint_deviation(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    command_channel: str,
    command_threshold: float = 0.05,
    default_positions: Sequence[float] | None = None,
) -> torch.Tensor:
    if not math.isfinite(command_threshold) or command_threshold < 0.0:
        raise ConfigError(
            f"stand_still_joint_deviation command_threshold must be non-negative, got {command_threshold}",
            code="CONFIG_OUT_OF_RANGE",
            path="command_threshold",
        )
    deviation = joint_deviation_l1(ctx, entity=entity, default_positions=default_positions)
    command = _command_tensor(ctx, command_channel)
    cmd_speed = _command_speed(command)
    standing = cmd_speed <= float(command_threshold)
    return torch.where(standing, deviation, torch.zeros_like(deviation))


def feet_slide(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    contact_threshold: float = 0.25,
    contact_semantic: str = "contact_force",
) -> torch.Tensor:
    if not math.isfinite(contact_threshold) or contact_threshold < 0.0:
        raise ConfigError(
            f"feet_slide contact_threshold must be finite and non-negative, got {contact_threshold}",
            code="CONFIG_OUT_OF_RANGE",
            path="contact_threshold",
        )
    num_feet = len(entity.body_field_names)
    vel = _cache.cached_state_fields(ctx, "transition", entity.body_field_names, "body_linear_velocity")
    if vel.shape[1] != 3 * num_feet:
        raise ConfigError(
            f"feet_slide expected body_linear_velocity width {3 * num_feet}, got {vel.shape[1]}",
            code="CONFIG_OUT_OF_RANGE",
            path="body_linear_velocity",
        )
    vel_3d = vel.reshape(vel.shape[0], num_feet, 3)
    planar_speed = torch.linalg.vector_norm(vel_3d[:, :, :2], dim=2)
    in_contact = (_body_contact_magnitudes(ctx, entity, contact_semantic) > float(contact_threshold)).to(
        dtype=planar_speed.dtype
    )
    result: torch.Tensor = (planar_speed * in_contact).sum(dim=1)
    return result


def _grow_slot_buffer(buffer: torch.Tensor, slots: int) -> torch.Tensor:
    if slots <= buffer.shape[0]:
        return buffer
    grown = buffer.new_zeros((slots, buffer.shape[1]))
    grown[: buffer.shape[0]] = buffer
    return grown


class FeetAirTime:
    def __init__(self, *, batch_size: int | None = None) -> None:
        self._batch_size = batch_size
        self._current_air_time: torch.Tensor | None = None
        self._was_in_contact: torch.Tensor | None = None

    def _ensure_buffers(self, rows: int, num_feet: int, device: torch.device) -> None:
        total_slots = max(rows, self._batch_size or rows)
        if (
            self._current_air_time is None
            or self._was_in_contact is None
            or self._current_air_time.shape[1] != num_feet
            or self._current_air_time.device != device
        ):
            self._current_air_time = torch.zeros((total_slots, num_feet), dtype=torch.float32, device=device)
            self._was_in_contact = torch.zeros((total_slots, num_feet), dtype=torch.bool, device=device)
            return
        self._current_air_time = _grow_slot_buffer(self._current_air_time, total_slots)
        self._was_in_contact = _grow_slot_buffer(self._was_in_contact, total_slots)

    def reset(self, mask: torch.Tensor) -> None:
        if self._current_air_time is None or self._was_in_contact is None:
            return
        bool_mask = mask.to(device=self._current_air_time.device, dtype=torch.bool).reshape(-1)
        target_slots = bool_mask.numel()
        if target_slots > self._current_air_time.shape[0]:
            self._ensure_buffers(target_slots, self._current_air_time.shape[1], self._current_air_time.device)
        self._current_air_time[:target_slots][bool_mask] = 0.0
        self._was_in_contact[:target_slots][bool_mask] = False

    def __call__(
        self,
        ctx: StepContext,
        *,
        entity: RobotEntityCfg,
        threshold_s: float,
        command_channel: str | None = None,
        command_threshold: float = 0.05,
        contact_semantic: str = "contact_force",
        contact_threshold: float = 0.25,
    ) -> torch.Tensor:
        if not math.isfinite(threshold_s) or threshold_s < 0.0:
            raise ConfigError(
                f"feet_air_time threshold_s must be finite and non-negative, got {threshold_s}",
                code="CONFIG_OUT_OF_RANGE",
                path="threshold_s",
            )
        dt = float(ctx.transition_dt) if ctx.transition_dt is not None else 0.02
        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"feet_air_time requires finite non-negative transition_dt, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="transition_dt",
            )
        magnitudes = _body_contact_magnitudes(ctx, entity, contact_semantic)
        in_contact = magnitudes > float(contact_threshold)
        rows, num_feet = int(in_contact.shape[0]), int(in_contact.shape[1])

        slot_ids = ctx.slot_ids
        max_slot = rows if slot_ids is None or slot_ids.numel() == 0 else max(rows, int(slot_ids.max().item()) + 1)
        self._ensure_buffers(max_slot, num_feet, in_contact.device)
        assert self._current_air_time is not None
        assert self._was_in_contact is not None

        if slot_ids is None or ctx._all_slots_contiguous:
            prev_air = self._current_air_time[:rows]
            prev_contact = self._was_in_contact[:rows]
        else:
            prev_air = self._current_air_time[slot_ids]
            prev_contact = self._was_in_contact[slot_ids]

        first_contact = in_contact & ~prev_contact
        last_air_time = torch.where(first_contact, prev_air, torch.zeros_like(prev_air))
        next_air = torch.where(in_contact, torch.zeros_like(prev_air), prev_air + dt)

        if slot_ids is None or ctx._all_slots_contiguous:
            self._current_air_time[:rows] = next_air
            self._was_in_contact[:rows] = in_contact
        else:
            self._current_air_time[slot_ids] = next_air
            self._was_in_contact[slot_ids] = in_contact

        reward = ((last_air_time - float(threshold_s)).clamp(min=0.0) * first_contact.to(dtype=torch.float32)).sum(
            dim=1
        )
        if command_channel is not None:
            cmd_speed = _command_speed(_command_tensor(ctx, command_channel))
            moving = cmd_speed > float(command_threshold)
            reward = torch.where(moving, reward, torch.zeros_like(reward))
        return reward


feet_air_time = FeetAirTime


class BipedFeetAirTime:
    """Reward alternating single-stance swing/stance duration for bipeds."""

    def __init__(self, *, batch_size: int | None = None) -> None:
        self._batch_size = batch_size
        self._current_air_time: torch.Tensor | None = None
        self._current_contact_time: torch.Tensor | None = None

    def _ensure_buffers(self, rows: int, num_feet: int, device: torch.device) -> None:
        total_slots = max(rows, self._batch_size or rows)
        if (
            self._current_air_time is None
            or self._current_contact_time is None
            or self._current_air_time.shape[1] != num_feet
            or self._current_air_time.device != device
        ):
            self._current_air_time = torch.zeros((total_slots, num_feet), dtype=torch.float32, device=device)
            self._current_contact_time = torch.zeros((total_slots, num_feet), dtype=torch.float32, device=device)
            return
        self._current_air_time = _grow_slot_buffer(self._current_air_time, total_slots)
        self._current_contact_time = _grow_slot_buffer(self._current_contact_time, total_slots)

    def reset(self, mask: torch.Tensor) -> None:
        if self._current_air_time is None or self._current_contact_time is None:
            return
        bool_mask = mask.to(device=self._current_air_time.device, dtype=torch.bool).reshape(-1)
        target_slots = bool_mask.numel()
        if target_slots > self._current_air_time.shape[0]:
            self._ensure_buffers(target_slots, self._current_air_time.shape[1], self._current_air_time.device)
        self._current_air_time[:target_slots][bool_mask] = 0.0
        self._current_contact_time[:target_slots][bool_mask] = 0.0

    def __call__(
        self,
        ctx: StepContext,
        *,
        entity: RobotEntityCfg,
        threshold_s: float,
        command_channel: str | None = None,
        command_threshold: float = 0.1,
        contact_semantic: str = "contact_force",
        contact_threshold: float = 0.25,
        overstay_scale: float = 0.0,
    ) -> torch.Tensor:
        if not math.isfinite(threshold_s) or threshold_s < 0.0:
            raise ConfigError(
                f"feet_air_time_positive_biped threshold_s must be finite and non-negative, got {threshold_s}",
                code="CONFIG_OUT_OF_RANGE",
                path="threshold_s",
            )
        if not math.isfinite(overstay_scale) or overstay_scale < 0.0:
            raise ConfigError(
                f"feet_air_time_positive_biped overstay_scale must be finite and non-negative, got {overstay_scale}",
                code="CONFIG_OUT_OF_RANGE",
                path="overstay_scale",
            )
        dt = float(ctx.transition_dt) if ctx.transition_dt is not None else 0.02
        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"feet_air_time_positive_biped requires finite non-negative transition_dt, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="transition_dt",
            )
        magnitudes = _body_contact_magnitudes(ctx, entity, contact_semantic)
        in_contact = magnitudes > float(contact_threshold)
        rows, num_feet = int(in_contact.shape[0]), int(in_contact.shape[1])

        slot_ids = ctx.slot_ids
        max_slot = rows if slot_ids is None or slot_ids.numel() == 0 else max(rows, int(slot_ids.max().item()) + 1)
        self._ensure_buffers(max_slot, num_feet, in_contact.device)
        assert self._current_air_time is not None
        assert self._current_contact_time is not None

        if slot_ids is None or ctx._all_slots_contiguous:
            prev_air = self._current_air_time[:rows]
            prev_contact = self._current_contact_time[:rows]
        else:
            prev_air = self._current_air_time[slot_ids]
            prev_contact = self._current_contact_time[slot_ids]

        contact_time = torch.where(in_contact, prev_contact + dt, torch.zeros_like(prev_contact))
        air_time = torch.where(in_contact, torch.zeros_like(prev_air), prev_air + dt)

        if slot_ids is None or ctx._all_slots_contiguous:
            self._current_air_time[:rows] = air_time
            self._current_contact_time[:rows] = contact_time
        else:
            self._current_air_time[slot_ids] = air_time
            self._current_contact_time[slot_ids] = contact_time

        in_mode_time = torch.where(in_contact, contact_time, air_time)
        single_stance = in_contact.sum(dim=1) == 1
        reward = torch.where(single_stance.unsqueeze(-1), in_mode_time, torch.zeros_like(in_mode_time)).amin(dim=1)
        reward = reward.clamp(max=float(threshold_s))
        if overstay_scale > 0.0:
            reward = reward - float(overstay_scale) * (air_time - float(threshold_s)).clamp(min=0.0).sum(dim=1)
        if command_channel is not None:
            cmd_speed = _command_speed(_command_tensor(ctx, command_channel))
            moving = cmd_speed > float(command_threshold)
            reward = torch.where(moving, reward, torch.zeros_like(reward))
        return reward


feet_air_time_positive_biped = BipedFeetAirTime


def feet_flight(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    contact_semantic: str = "contact_force",
    contact_threshold: float = 0.25,
) -> torch.Tensor:
    """Penalize simultaneous flight of all selected feet."""
    if not math.isfinite(contact_threshold) or contact_threshold < 0.0:
        raise ConfigError(
            f"feet_flight contact_threshold must be finite and non-negative, got {contact_threshold}",
            code="CONFIG_OUT_OF_RANGE",
            path="contact_threshold",
        )
    in_contact = _body_contact_magnitudes(ctx, entity, contact_semantic) > float(contact_threshold)
    return (~in_contact).all(dim=1).to(dtype=torch.float32)


def feet_lateral_distance_l2(
    ctx: StepContext,
    *,
    root_entity: RobotEntityCfg,
    feet_entity: RobotEntityCfg,
    target_distance_m: float,
) -> torch.Tensor:
    """Penalize squared error from the desired signed lateral separation between left and right feet."""
    if len(feet_entity.body_field_names) != 2:
        raise ConfigError(
            "feet_lateral_distance_l2 requires feet_entity with exactly two feet in left-to-right order",
            code="CONFIG_OUT_OF_RANGE",
            path="feet_entity",
        )
    if not math.isfinite(target_distance_m):
        raise ConfigError(
            f"feet_lateral_distance_l2 target_distance_m must be finite, got {target_distance_m}",
            code="CONFIG_OUT_OF_RANGE",
            path="target_distance_m",
        )
    root_pose = _cache.body_pose(ctx, root_entity)
    feet_pose = _cache.body_pose(ctx, feet_entity).reshape(root_pose.shape[0], 2, 7)
    delta_w = feet_pose[:, 0, :3] - feet_pose[:, 1, :3]
    separation = _cache.quat_rotate_inverse(_cache.yaw_quat(root_pose[:, 3:7]), delta_w)
    return (separation[:, 1] - float(target_distance_m)).square()


def joint_vel_l1(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    velocities = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_velocity")
    return velocities.abs().sum(dim=1)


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
    if not math.isfinite(frequency_hz) or frequency_hz <= 0.0:
        raise ConfigError(
            f"gait_phase_contact frequency_hz must be finite and positive, got {frequency_hz}",
            code="CONFIG_OUT_OF_RANGE",
            path="gait_phase_contact.frequency_hz",
        )
    c_a = _body_contact_magnitudes(ctx, group_a, contact_semantic) > contact_threshold
    c_b = _body_contact_magnitudes(ctx, group_b, contact_semantic) > contact_threshold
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
    cmd_speed = _command_speed(command)
    moving = cmd_speed > moving_threshold

    moving_match = torch.where(
        sin_phi > deadzone,
        swing_a_stance_b,
        torch.where(sin_phi < -deadzone, stance_a_swing_b, torch.full_like(sin_phi, 0.5)),
    )
    return torch.where(moving, moving_match, both_stance)


def _body_contact_magnitudes(
    ctx: StepContext,
    entity: RobotEntityCfg,
    contact_semantic: str,
) -> torch.Tensor:
    raw = _cache.cached_state_fields(ctx, "transition", entity.body_field_names, contact_semantic)
    num_bodies = len(entity.body_field_names)
    if raw.shape[1] == num_bodies:
        return raw.abs()
    if raw.shape[1] == 3 * num_bodies:
        mag: torch.Tensor = torch.linalg.vector_norm(raw.reshape(raw.shape[0], num_bodies, 3), dim=2)
        return mag
    raise ConfigError(
        f"{contact_semantic} width {raw.shape[1]} does not match {num_bodies} scalar or 3-D bodies",
        code="CONFIG_OUT_OF_RANGE",
        path=contact_semantic,
    )


def _default_positions_tensor(
    positions: torch.Tensor,
    entity: RobotEntityCfg,
    override: Sequence[float] | None,
) -> torch.Tensor:
    values = entity.joint_default_positions if override is None else tuple(float(v) for v in override)
    if len(values) != positions.shape[1]:
        raise ConfigError(
            f"default_positions length {len(values)} != selected joint count {positions.shape[1]}",
            code="CONFIG_OUT_OF_RANGE",
            path="default_positions",
        )
    return positions.new_tensor(values).unsqueeze(0)


def _command_speed(command: torch.Tensor) -> torch.Tensor:
    speed: torch.Tensor = torch.linalg.vector_norm(command[:, :2], dim=1)
    if command.shape[1] >= 3:
        speed = speed + 0.25 * command[:, 2].abs()
    return speed


def _command_tensor(ctx: StepContext, channel: str) -> torch.Tensor:
    if channel not in ctx.transition_state:
        raise ConfigError(
            f"missing command channel {channel!r} in transition_state",
            code="CONFIG_MISSING_FIELD",
            path=channel,
        )
    return ctx.transition_state[channel]


__all__ = [
    "BipedFeetAirTime",
    "FeetAirTime",
    "action_l2",
    "action_rate_l2",
    "ang_vel_xy_l2",
    "base_height_l2",
    "feet_air_time",
    "feet_air_time_positive_biped",
    "feet_flight",
    "feet_lateral_distance_l2",
    "feet_slide",
    "flat_orientation_l2",
    "gait_phase_contact",
    "is_alive",
    "is_terminated",
    "is_terminated_term",
    "joint_acc_l2",
    "joint_deviation_l1",
    "joint_deviation_l2",
    "joint_pos_l2",
    "joint_pos_limits",
    "joint_torque_l2",
    "joint_vel_l1",
    "joint_vel_l2",
    "lin_vel_z_l2",
    "stand_still_joint_deviation",
    "track_ang_vel_z",
    "track_ang_vel_z_world",
    "track_lin_vel_xy",
    "track_lin_vel_xy_yaw_frame",
    "undesired_contacts",
]
