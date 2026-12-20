"""Task-agnostic metric helpers for training logs (not deploy/export)."""

from __future__ import annotations

from collections.abc import Mapping
from typing import cast

import torch

from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.direct.types import StepContext
from kinegen.core.mdp.lib import _cache


def body_pose(state: Mapping[str, torch.Tensor], entity: RobotEntityCfg) -> torch.Tensor:
    return _cache.concat_fields(state, entity.body_field_names, "body_pose")


def body_lin_vel_b(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    return _cache.body_lin_vel_b(ctx, entity)


def body_ang_vel_b(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    return _cache.body_ang_vel_b(ctx, entity)


def upright_from_pose(pose: torch.Tensor) -> torch.Tensor:
    return 1.0 - 2.0 * (pose[:, 3].square() + pose[:, 4].square())


def planar_displacement(pose: torch.Tensor) -> torch.Tensor:
    return cast(torch.Tensor, torch.linalg.vector_norm(pose[:, :2], dim=1))


def body_scalar_field(
    state: Mapping[str, torch.Tensor],
    entity: RobotEntityCfg,
    semantic: str,
) -> torch.Tensor:
    return _cache.concat_fields(state, entity.body_field_names, semantic)[:, 0]


def body_field_mean(
    state: Mapping[str, torch.Tensor],
    entity: RobotEntityCfg,
    semantic: str,
) -> torch.Tensor:
    return _cache.concat_fields(state, entity.body_field_names, semantic).mean(dim=1)


def terrain_height_extrema(
    state: Mapping[str, torch.Tensor],
    entity: RobotEntityCfg,
) -> tuple[torch.Tensor, torch.Tensor]:
    height = _cache.concat_fields(state, entity.body_field_names, "terrain_height")
    return height.amax(dim=1), height.amin(dim=1)


def action_rate(ctx: StepContext) -> torch.Tensor:
    return (ctx.policy_actions - ctx.previous_policy_actions).pow(2).sum(dim=1)


def action_clip_fraction(policy_actions: torch.Tensor, *, clip: float) -> torch.Tensor:
    return (policy_actions.abs() > clip).float().mean(dim=1)


__all__ = [
    "action_clip_fraction",
    "action_rate",
    "body_ang_vel_b",
    "body_field_mean",
    "body_lin_vel_b",
    "body_pose",
    "body_scalar_field",
    "planar_displacement",
    "terrain_height_extrema",
    "upright_from_pose",
]
