from __future__ import annotations

from collections.abc import Mapping
from functools import lru_cache
from typing import cast

import torch

from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.direct.types import StepContext
from kinegen.errors import ConfigError


@lru_cache(maxsize=16)
def _gravity_vec(dtype: torch.dtype, device: torch.device) -> torch.Tensor:
    return torch.tensor((0.0, 0.0, -1.0), dtype=dtype, device=device).unsqueeze(0)


def yaw_quat(quat_xyzw: torch.Tensor) -> torch.Tensor:
    """Extract the pure Z-yaw unit quaternion from an xyzw batch (exact for arbitrary roll/pitch)."""
    qx = quat_xyzw[:, 0:1]
    qy = quat_xyzw[:, 1:2]
    qz = quat_xyzw[:, 2:3]
    qw = quat_xyzw[:, 3:4]
    yaw = torch.atan2(2.0 * (qw * qz + qx * qy), 1.0 - 2.0 * (qy.square() + qz.square()))
    half = 0.5 * yaw
    zeros = torch.zeros_like(half)
    return torch.cat((zeros, zeros, torch.sin(half), torch.cos(half)), dim=1)


def quat_rotate_inverse(quat_xyzw: torch.Tensor, vector: torch.Tensor) -> torch.Tensor:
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
    key = (state_slot, prefixes, semantic)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    state = ctx.transition_state if state_slot == "transition" else ctx.raw_state
    result = concat_fields(state, prefixes, semantic)
    ctx._cache[key] = result
    return result


def body_pose(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    return cached_state_fields(ctx, "transition", entity.body_field_names, "body_pose")


def body_lin_vel_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    key = ("body_lin_vel_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    pose = body_pose(ctx, entity)
    world_vel = cached_state_fields(ctx, "transition", entity.body_field_names, "body_linear_velocity")
    result = quat_rotate_inverse(pose[:, 3:7], world_vel[:, :3])
    ctx._cache[key] = result
    return result


def body_lin_vel_yaw(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    key = ("body_lin_vel_yaw", entity.body_field_names)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    pose = body_pose(ctx, entity)
    world_vel = cached_state_fields(ctx, "transition", entity.body_field_names, "body_linear_velocity")
    result = quat_rotate_inverse(yaw_quat(pose[:, 3:7]), world_vel[:, :3])
    ctx._cache[key] = result
    return result


def body_ang_vel_w(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    key = ("body_ang_vel_w", entity.body_field_names)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    result = cached_state_fields(ctx, "transition", entity.body_field_names, "body_angular_velocity")[:, :3]
    ctx._cache[key] = result
    return result


def body_ang_vel_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    key = ("body_ang_vel_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    pose = body_pose(ctx, entity)
    world_ang = cached_state_fields(ctx, "transition", entity.body_field_names, "body_angular_velocity")
    result = quat_rotate_inverse(pose[:, 3:7], world_ang[:, :3])
    ctx._cache[key] = result
    return result


def projected_gravity_b(ctx: StepContext, entity: RobotEntityCfg) -> torch.Tensor:
    key = ("projected_gravity_b", entity.body_field_names)
    cached = ctx._cache.get(key)
    if isinstance(cached, torch.Tensor):
        return cached
    pose = body_pose(ctx, entity)
    gravity = _gravity_vec(pose.dtype, pose.device).expand(pose.shape[0], 3)
    result = quat_rotate_inverse(pose[:, 3:7], gravity)
    ctx._cache[key] = result
    return result
