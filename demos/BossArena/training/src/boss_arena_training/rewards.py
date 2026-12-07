"""Custom RL reward terms for 10x PhantomX MeleeAttack and Pounce skills."""

from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.direct.types import StepContext
from uerl.core.mdp.lib import _cache
from uerl.core.mdp.lib.metrics import body_pose


def _cycle_phase(
    ctx: StepContext,
    reference: torch.Tensor,
    *,
    cycle_s: float,
) -> torch.Tensor:
    rows = reference.shape[0]
    elapsed = (
        torch.zeros(rows, dtype=torch.float64, device=reference.device)
        if ctx.episode_elapsed_s is None
        else ctx.episode_elapsed_s.to(device=reference.device, dtype=torch.float64).reshape(rows)
    )
    return torch.remainder(elapsed / float(cycle_s), 1.0).to(dtype=torch.float32)


def _body_lin_vel(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    pose = body_pose(ctx.transition_state, entity)
    world_vel = _cache.concat_fields(ctx.transition_state, entity.body_field_names, "body_linear_velocity")
    return _cache.quat_rotate_inverse(pose[:, 3:7], world_vel[:, :3])


def _projected_gravity_xy_sq(state: Mapping[str, torch.Tensor], entity: RobotEntityCfg) -> torch.Tensor:
    pose = body_pose(state, entity)
    gravity = pose.new_tensor([0.0, 0.0, -1.0]).expand(pose.shape[0], 3)
    projected = _cache.quat_rotate_inverse(pose[:, 3:7], gravity)
    return projected[:, :2].pow(2).sum(dim=1)


def melee_windup_rear_up(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    front_feet: RobotEntityCfg,
    support_feet: RobotEntityCfg,
    front_thighs: RobotEntityCfg,
    cycle_s: float = 1.6,
    target_clearance_m: float = 1.60,
) -> torch.Tensor:
    """Reward rearing front legs clear of ground while rear/mid legs brace during [0, 0.55)."""

    clearance = _cache.concat_fields(ctx.transition_state, base.body_field_names, "ground_clearance")[:, 0]
    front_contact = _cache.concat_fields(ctx.transition_state, front_feet.body_field_names, "contact").to(
        dtype=torch.float32
    )
    front_force = _cache.concat_fields(
        ctx.transition_state, front_feet.body_field_names, "contact_force"
    ).to(dtype=torch.float32)
    support_contact = _cache.concat_fields(
        ctx.transition_state, support_feet.body_field_names, "contact"
    ).to(dtype=torch.float32)
    thigh_pos = _cache.concat_fields(ctx.transition_state, front_thighs.joint_field_names, "joint_position")

    front_air = 1.0 - front_contact.mean(dim=1)
    front_unload = 1.0 - (front_force.mean(dim=1) / 3000.0).clamp(min=0.0, max=1.0)
    support_stance = support_contact.mean(dim=1)
    thigh_lift = (thigh_pos - 0.15).abs().mean(dim=1).clamp(max=0.85) / 0.85
    clearance_gate = torch.exp(-((clearance - target_clearance_m) / 0.60).square())
    score = (
        (0.50 * front_air + 0.30 * front_unload + 0.20 * thigh_lift)
        * (0.35 + 0.65 * support_stance)
        * clearance_gate
    )

    phase = _cycle_phase(ctx, clearance, cycle_s=cycle_s)
    return torch.where(phase < 0.55, score, torch.zeros_like(score))


def melee_slam_impact(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    front_feet: RobotEntityCfg,
    support_feet: RobotEntityCfg,
    cycle_s: float = 1.6,
    slam_force_scale_n: float = 12000.0,
) -> torch.Tensor:
    """Reward heavy front-leg slam into ground contact during [0.55, 0.85)."""

    del base
    front_contact = _cache.concat_fields(ctx.transition_state, front_feet.body_field_names, "contact").to(
        dtype=torch.float32
    )
    front_force = _cache.concat_fields(
        ctx.transition_state, front_feet.body_field_names, "contact_force"
    ).to(dtype=torch.float32)
    support_contact = _cache.concat_fields(
        ctx.transition_state, support_feet.body_field_names, "contact"
    ).to(dtype=torch.float32)

    front_hit = front_contact.mean(dim=1)
    impact = (front_force.sum(dim=1) / float(slam_force_scale_n)).clamp(max=1.0)
    support_stance = support_contact.mean(dim=1)
    score = (0.40 * front_hit + 0.60 * impact) * (0.35 + 0.65 * support_stance)

    phase = _cycle_phase(ctx, front_hit, cycle_s=cycle_s)
    active = (phase >= 0.55) & (phase < 0.85)
    return torch.where(active, score, torch.zeros_like(score))


def melee_recovery_stance(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    all_feet: RobotEntityCfg,
    cycle_s: float = 1.6,
    target_clearance_m: float = 1.35,
) -> torch.Tensor:
    """Reward recovering into balanced 6-leg stance after melee slam during [0.85, 1.0)."""

    clearance = _cache.concat_fields(ctx.transition_state, base.body_field_names, "ground_clearance")[:, 0]
    feet_planted = (
        _cache.concat_fields(ctx.transition_state, all_feet.body_field_names, "contact")
        .to(dtype=torch.float32)
        .mean(dim=1)
    )
    height_ok = torch.exp(-((clearance - target_clearance_m) / 0.40).square())
    upright_ok = torch.exp(-_projected_gravity_xy_sq(ctx.transition_state, base) / 0.15)
    score = 0.45 * feet_planted + 0.35 * height_ok + 0.20 * upright_ok

    phase = _cycle_phase(ctx, clearance, cycle_s=cycle_s)
    return torch.where(phase >= 0.85, score, torch.zeros_like(score))


def planar_drift_l2(ctx: StepContext, *, base: RobotEntityCfg) -> torch.Tensor:
    """Penalize planar base drift during in-place melee swings."""

    body_vel = _body_lin_vel(ctx, base)
    return body_vel[:, :2].pow(2).sum(dim=1)


def pounce_crouch_charge(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    all_feet: RobotEntityCfg,
    cycle_s: float = 2.4,
    crouch_height_m: float = 0.75,
) -> torch.Tensor:
    """Reward coiling down on planted legs before leaping during [0.0, 0.30)."""

    clearance = _cache.concat_fields(ctx.transition_state, base.body_field_names, "ground_clearance")[:, 0]
    feet_planted = (
        _cache.concat_fields(ctx.transition_state, all_feet.body_field_names, "contact")
        .to(dtype=torch.float32)
        .mean(dim=1)
    )
    crouch_ok = torch.exp(-((clearance - crouch_height_m) / 0.32).square())
    score = crouch_ok * (0.40 + 0.60 * feet_planted)

    phase = _cycle_phase(ctx, clearance, cycle_s=cycle_s)
    return torch.where(phase < 0.30, score, torch.zeros_like(score))


def pounce_airborne_leap(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    all_feet: RobotEntityCfg,
    cycle_s: float = 2.4,
    base_height_m: float = 1.40,
    peak_gain_m: float = 0.85,
    target_surge_mps: float = 3.0,
) -> torch.Tensor:
    """Reward airborne ballistic leap with upward clearance and forward surge during [0.30, 0.65)."""

    clearance = _cache.concat_fields(ctx.transition_state, base.body_field_names, "ground_clearance")[:, 0]
    feet_airborne = 1.0 - (
        _cache.concat_fields(ctx.transition_state, all_feet.body_field_names, "contact")
        .to(dtype=torch.float32)
        .mean(dim=1)
    )
    apex_norm = ((clearance - base_height_m) / float(peak_gain_m)).clamp(min=0.0, max=1.2)
    body_vel = _body_lin_vel(ctx, base)
    vz_norm = (body_vel[:, 2] / 2.5).clamp(min=0.0, max=1.2)
    surge_norm = (body_vel[:, 0] / float(target_surge_mps)).clamp(min=-0.6, max=1.3)
    forward_gate = (body_vel[:, 0] / 1.2).clamp(min=0.0, max=1.0)
    air_score = 0.25 * feet_airborne + 0.18 * apex_norm + 0.12 * vz_norm
    score = 0.45 * surge_norm + air_score * (0.25 + 0.75 * forward_gate)

    phase = _cycle_phase(ctx, clearance, cycle_s=cycle_s)
    active = (phase >= 0.30) & (phase < 0.65)
    return torch.where(active, score, torch.zeros_like(score))


def pounce_landing_recovery(
    ctx: StepContext,
    *,
    base: RobotEntityCfg,
    all_feet: RobotEntityCfg,
    cycle_s: float = 2.4,
    target_clearance_m: float = 1.35,
) -> torch.Tensor:
    """Reward cushioned 6-leg landing recovery after pounce during [0.65, 1.0)."""

    clearance = _cache.concat_fields(ctx.transition_state, base.body_field_names, "ground_clearance")[:, 0]
    feet_planted = (
        _cache.concat_fields(ctx.transition_state, all_feet.body_field_names, "contact")
        .to(dtype=torch.float32)
        .mean(dim=1)
    )
    height_ok = torch.exp(-((clearance - target_clearance_m) / 0.40).square())
    upright_ok = torch.exp(-_projected_gravity_xy_sq(ctx.transition_state, base) / 0.18)
    score = 0.45 * feet_planted + 0.35 * height_ok + 0.20 * upright_ok

    phase = _cycle_phase(ctx, clearance, cycle_s=cycle_s)
    return torch.where(phase >= 0.65, score, torch.zeros_like(score))


__all__ = [
    "melee_recovery_stance",
    "melee_slam_impact",
    "melee_windup_rear_up",
    "planar_drift_l2",
    "pounce_airborne_leap",
    "pounce_crouch_charge",
    "pounce_landing_recovery",
]
