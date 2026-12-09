"""Task-agnostic termination term functions."""

from __future__ import annotations

import math

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.direct.types import StepContext
from uerl.core.mdp.lib import _cache
from uerl.errors import ConfigError


def time_out(ctx: StepContext, *, max_steps: int) -> torch.Tensor:
    """Terminate when ``episode_steps >= max_steps`` (inclusive boundary)."""

    return ctx.episode_steps >= max_steps


def time_out_seconds(ctx: StepContext, *, max_seconds: float) -> torch.Tensor:
    """Truncate after a completed transition reaches the simulated-time horizon."""

    if ctx.episode_elapsed_s is None:
        raise ValueError("time_out_seconds requires episode_elapsed_s")
    if max_seconds <= 0.0:
        return torch.zeros_like(ctx.episode_steps, dtype=torch.bool)
    return ctx.episode_elapsed_s >= max_seconds


def bad_orientation(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    limit_rad: float,
) -> torch.Tensor:
    """Fail when projected tilt angle exceeds ``limit_rad`` (strict ``>``).

    Exactly ``limit_rad`` does **not** terminate.
    """

    pose = _cache.body_pose(ctx, entity)
    # upright = z-component of body z-axis ≈ 1 - 2(qx²+qy²) for XYZW quat.
    upright = 1.0 - 2.0 * (pose[:, 3].square() + pose[:, 4].square())
    tilt = torch.acos(upright.clamp(-1.0, 1.0))
    return tilt > limit_rad


def contact_force_exceeds(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    threshold_n: float,
) -> torch.Tensor:
    """Fail when any selected body's contact-force magnitude exceeds threshold (``>``).

    Supports both UE's 1-D scalar ``contact_force`` per body (shape ``(N, K)``)
    and 3-D contact-force vectors per body (shape ``(N, 3 * K)``).
    """

    if not math.isfinite(threshold_n) or threshold_n < 0.0:
        raise ConfigError(
            f"contact_force_exceeds threshold_n must be finite and non-negative, got {threshold_n}",
            code="CONFIG_OUT_OF_RANGE",
            path="threshold_n",
        )
    forces = _cache.cached_state_fields(ctx, "transition", entity.body_field_names, "contact_force")
    num_bodies = len(entity.body_field_names)
    if forces.shape[1] == num_bodies:
        magnitude = forces.abs().amax(dim=1)
    elif forces.shape[1] == 3 * num_bodies:
        magnitude = torch.linalg.vector_norm(forces.reshape(forces.shape[0], num_bodies, 3), dim=2).amax(dim=1)
    else:
        raise ConfigError(
            f"contact_force width {forces.shape[1]} does not match {num_bodies} scalar or 3-D bodies",
            code="CONFIG_OUT_OF_RANGE",
            path="contact_force",
        )
    exceeded: torch.Tensor = magnitude > threshold_n
    return exceeded


def root_height_below(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    minimum_m: float,
) -> torch.Tensor:
    """Fail when the first selected body's height is strictly below ``minimum_m``."""

    pose = _cache.body_pose(ctx, entity)
    return pose[:, 2] < minimum_m


def ground_clearance_below(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    minimum_m: float,
) -> torch.Tensor:
    """Fail when any selected body's terrain-relative ``ground_clearance`` is below ``minimum_m``."""

    if not math.isfinite(minimum_m):
        raise ConfigError(
            f"ground_clearance_below minimum_m must be finite, got {minimum_m}",
            code="CONFIG_OUT_OF_RANGE",
            path="minimum_m",
        )
    clearance = _cache.cached_state_fields(ctx, "transition", entity.body_field_names, "ground_clearance")
    below: torch.Tensor = clearance.amin(dim=1) < float(minimum_m)
    return below


def joint_limit_violated(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
) -> torch.Tensor:
    """Fail when any selected joint position is outside its topology limits (``>`/`<``).

    Limits are bound onto ``entity`` during ``resolve`` so callers only pass the
    entity selector (ticket signature).
    """

    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    violated = torch.zeros(positions.shape[0], dtype=torch.bool, device=positions.device)
    for column, (lower, upper) in enumerate(zip(entity.joint_lower_limits, entity.joint_upper_limits, strict=True)):
        value = positions[:, column]
        if lower is not None:
            violated |= value < lower
        if upper is not None:
            violated |= value > upper
    return violated


def joint_abs_exceeds(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    limit: float,
) -> torch.Tensor:
    """Fail when any selected joint's absolute position exceeds ``limit`` (strict ``>``)."""

    if limit <= 0.0:
        raise ConfigError(
            f"joint_abs_exceeds limit must be positive, got {limit}",
            code="CONFIG_OUT_OF_RANGE",
            path="limit",
        )
    positions = _cache.cached_state_fields(ctx, "transition", entity.joint_field_names, "joint_position")
    return positions.abs().amax(dim=1) > limit


__all__ = [
    "bad_orientation",
    "contact_force_exceeds",
    "ground_clearance_below",
    "joint_abs_exceeds",
    "joint_limit_violated",
    "root_height_below",
    "time_out",
    "time_out_seconds",
]
