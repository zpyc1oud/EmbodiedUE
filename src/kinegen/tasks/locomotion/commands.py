from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass, field
from typing import Protocol

import torch

from kinegen.errors import ConfigError


def quat_heading(rotation: torch.Tensor) -> torch.Tensor:
    """Extract yaw heading (radians) from xyzw quaternions of shape (N, 4)."""
    x, y, z, w = rotation.unbind(dim=-1)
    return torch.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y.square() + z.square()))


def wrap_angle(angle: torch.Tensor) -> torch.Tensor:
    """Wrap angles (radians) into [-pi, pi)."""
    return torch.remainder(angle + math.pi, 2.0 * math.pi) - math.pi


def yaw_rate_from_heading_error(
    heading_error: torch.Tensor,
    *,
    stiffness: float,
    max_yaw_rate: float,
) -> torch.Tensor:
    """Compute clamped proportional yaw rate command from heading error."""
    return torch.clamp(stiffness * heading_error, -max_yaw_rate, max_yaw_rate)


class UniformVelocityCommandConfig(Protocol):
    @property
    def lin_vel_x_min(self) -> float: ...
    @property
    def lin_vel_x_max(self) -> float: ...
    @property
    def lin_vel_y_min(self) -> float: ...
    @property
    def lin_vel_y_max(self) -> float: ...
    @property
    def ang_vel_z_min(self) -> float: ...
    @property
    def ang_vel_z_max(self) -> float: ...
    @property
    def heading_min(self) -> float: ...
    @property
    def heading_max(self) -> float: ...
    @property
    def heading_command(self) -> bool: ...
    @property
    def heading_control_stiffness(self) -> float: ...
    @property
    def standing_probability(self) -> float: ...
    @property
    def resampling_time_s(self) -> float: ...


def _require_body_pose(raw_state: Mapping[str, torch.Tensor], pose_field: str) -> torch.Tensor:
    pose = raw_state.get(pose_field)
    if pose is None:
        raise ConfigError(
            f"velocity commands require '{pose_field}'",
            code="CONFIG_MISSING_FIELD",
            path=pose_field,
        )
    return pose.reshape(pose.shape[0], -1)


@dataclass(slots=True)
class UniformVelocityCommandSource:
    """Reusable Isaac-Lab-style uniform planar velocity command generator."""

    config: UniformVelocityCommandConfig
    batch_size: int
    pose_field: str = "robot.body.base.body_pose"
    device: str | torch.device = "cpu"
    run_seed: int = 42
    _generator: torch.Generator = field(init=False, repr=False)
    _velocity: torch.Tensor = field(init=False, repr=False)
    _sampled_xy: torch.Tensor = field(init=False, repr=False)
    _sampled_yaw: torch.Tensor = field(init=False, repr=False)
    _target_heading: torch.Tensor = field(init=False, repr=False)
    _standing: torch.Tensor = field(init=False, repr=False)
    _time_left: torch.Tensor = field(init=False, repr=False)
    _pending_dt: float | None = field(init=False, repr=False, default=None)

    def __post_init__(self) -> None:
        self._generator = torch.Generator(device="cpu").manual_seed(int(self.run_seed))
        self._velocity = torch.zeros((self.batch_size, 3), dtype=torch.float32, device=self.device)
        self._sampled_xy = torch.zeros((self.batch_size, 2), dtype=torch.float32, device=self.device)
        self._sampled_yaw = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._target_heading = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._standing = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._time_left = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._pending_dt = None

    def with_batch_size(self, batch_size: int) -> UniformVelocityCommandSource:
        if batch_size == self.batch_size:
            return self
        return UniformVelocityCommandSource(
            config=self.config,
            batch_size=batch_size,
            pose_field=self.pose_field,
            device=self.device,
            run_seed=self.run_seed,
        )

    def channels(self) -> Mapping[str, int]:
        return {"velocity": 3}

    def current(self) -> Mapping[str, torch.Tensor]:
        return {"velocity": self._velocity}

    def note_control_dt(self, dt: float) -> None:
        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"control frame dt must be finite and non-negative, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="dt",
            )
        self._pending_dt = float(dt)

    def _uniform(self, low: float, high: float, count: int) -> torch.Tensor:
        if low == high:
            return torch.full((count,), float(low), dtype=torch.float32, device=self.device)
        draw = torch.empty((count,), dtype=torch.float32)
        draw.uniform_(float(low), float(high), generator=self._generator)
        return draw.to(device=self.device)

    def _sample_rows(self, mask: torch.Tensor) -> None:
        count = int(mask.sum().item())
        if count == 0:
            return
        cfg = self.config
        self._sampled_xy[mask, 0] = self._uniform(cfg.lin_vel_x_min, cfg.lin_vel_x_max, count)
        self._sampled_xy[mask, 1] = self._uniform(cfg.lin_vel_y_min, cfg.lin_vel_y_max, count)
        self._sampled_yaw[mask] = self._uniform(cfg.ang_vel_z_min, cfg.ang_vel_z_max, count)
        self._target_heading[mask] = self._uniform(cfg.heading_min, cfg.heading_max, count)
        self._standing[mask] = self._uniform(0.0, 1.0, count) <= cfg.standing_probability
        self._time_left[mask] = float(cfg.resampling_time_s)

    def _refresh_velocity(self, pose: torch.Tensor) -> None:
        cfg = self.config
        velocity = torch.empty((pose.shape[0], 3), dtype=torch.float32, device=self.device)
        velocity[:, :2] = self._sampled_xy
        if cfg.heading_command:
            yaw = quat_heading(pose[:, 3:7].to(device=self.device, dtype=torch.float32))
            error = wrap_angle(self._target_heading - yaw)
            velocity[:, 2] = torch.clamp(
                error * cfg.heading_control_stiffness,
                cfg.ang_vel_z_min,
                cfg.ang_vel_z_max,
            )
        else:
            velocity[:, 2] = self._sampled_yaw
        velocity[self._standing] = 0.0
        self._velocity = velocity

    def reset(self, reset_mask: torch.Tensor, post_reset_state: Mapping[str, torch.Tensor]) -> None:
        mask = reset_mask.to(device=self.device, dtype=torch.bool).reshape(-1)
        if mask.numel() != self.batch_size:
            raise ConfigError("reset_mask length must match batch_size", code="CONFIG_OUT_OF_RANGE", path="reset_mask")
        self._sample_rows(mask)
        pose = _require_body_pose(post_reset_state, self.pose_field)
        self._refresh_velocity(pose)

    def update(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        pose = _require_body_pose(raw_state, self.pose_field)
        dt = self._pending_dt
        self._pending_dt = None
        if dt is not None and dt > 0.0:
            self._time_left -= dt
            due = self._time_left <= 0.0
            if bool(due.any()):
                self._sample_rows(due)
        self._refresh_velocity(pose)

    def refresh(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        self.update(raw_state)


__all__ = [
    "UniformVelocityCommandConfig",
    "UniformVelocityCommandSource",
    "quat_heading",
    "wrap_angle",
    "yaw_rate_from_heading_error",
]
