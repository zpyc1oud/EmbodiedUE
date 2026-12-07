"""Shared per-step field concatenation and kinematics cache on StepContext."""

from __future__ import annotations

from collections.abc import Mapping
from functools import lru_cache
from typing import cast

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.direct.types import StepContext
from uerl.errors import ConfigError


@lru_cache(maxsize=16)
def _gravity_vec(dtype: torch.dtype, device: torch.device) -> torch.Tensor:
    return torch.tensor((0.0, 0.0, -1.0), dtype=dtype, device=device).unsqueeze(0)


def quat_rotate_inverse(quat_xyzw: torch.Tensor, vector: torch.Tensor) -> torch.Tensor:
    """Rotate ``vector`` by the inverse of unit quaternion ``quat_xyzw`` (xyzw)."""

    xyz = quat_xyzw[:, :3]
    w = quat_xyzw[:, 3:4]
    return cast(
        torch.Tensor,
        vector * (2.0 * w.square() - 1.0)
        - 2.0 * w * torch.linalg.cross(xyz, vector, dim=1)
        + 2.0 * xyz * (xyz * vector).sum(dim=1, keepdim=True),
    )


def concat_fields(
    state: Mapping[str, torch.Tensor],
    prefixes: tuple[str, ...],
    semantic: str,
) -> torch.Tensor:
    """Concatenate ordered named state fields along feature dim 1."""

    if not prefixes:
        raise ConfigError(
            f"entity resolved no targets for semantic {semantic!r}",
            code="CONFIG_OUT_OF_RANGE",
            path="entity",
        )
    if len(prefixes) == 1:
        name = f"{prefixes[0]}.{semantic}"
        value = state.get(name)
        if value is None:
            raise ConfigError(
                f"missing state field {name!r}",
                code="CONFIG_MISSING_FIELD",
                path=name,
            )
        return value.reshape(value.shape[0], -1)
    tensors = []
    for prefix in prefixes:
        name = f"{prefix}.{semantic}"
        value = state.get(name)
        if value is None:
            raise ConfigError(
                f"missing state field {name!r}",
                code="CONFIG_MISSING_FIELD",
                path=name,
            )
        tensors.append(value.reshape(value.shape[0], -1))
    return torch.cat(tensors, dim=1)


def cached_state_fields(
    ctx: StepContext,
    state_slot: str,
    prefixes: tuple[str, ...],
    semantic: str,
) -> torch.Tensor:
    """Concatenate named fields once per StepContext and state source (transition vs raw)."""

    key = (state_slot, prefixes, semantic)
    cached = ctx._cache.get(key)
    if cached is not None:
        return cast(torch.Tensor, cached)
    state = ctx.transition_state if state_slot == "transition" else ctx.raw_state
    result = concat_fields(state, prefixes, semantic)
    ctx._cache[key] = result
    return result


def body_pose(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    """Return cached Nx7 body pose from ``transition_state``."""

    return cached_state_fields(ctx, "transition", entity.body_field_names, "body_pose")


def body_lin_vel_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    """Return cached body-frame linear velocity (Nx3) from ``transition_state``."""

    key = ("body_lin_vel_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if cached is not None:
        return cast(torch.Tensor, cached)
    pose = body_pose(ctx, entity)
    world_vel = cached_state_fields(ctx, "transition", entity.body_field_names, "body_linear_velocity")
    result = quat_rotate_inverse(pose[:, 3:7], world_vel[:, :3])
    ctx._cache[key] = result
    return result


def body_ang_vel_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    """Return cached body-frame angular velocity (Nx3) from ``transition_state``."""

    key = ("body_ang_vel_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if cached is not None:
        return cast(torch.Tensor, cached)
    pose = body_pose(ctx, entity)
    world_ang = cached_state_fields(ctx, "transition", entity.body_field_names, "body_angular_velocity")
    result = quat_rotate_inverse(pose[:, 3:7], world_ang[:, :3])
    ctx._cache[key] = result
    return result


def projected_gravity_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    """Return cached body-frame projected unit gravity (Nx3) from ``transition_state``."""

    key = ("projected_gravity_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if cached is not None:
        return cast(torch.Tensor, cached)
    pose = body_pose(ctx, entity)
    gravity = _gravity_vec(pose.dtype, pose.device).expand(pose.shape[0], 3)
    result = quat_rotate_inverse(pose[:, 3:7], gravity)
    ctx._cache[key] = result
    return result
