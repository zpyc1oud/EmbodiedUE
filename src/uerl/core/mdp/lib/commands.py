"""Reusable command publishers for multi-robot locomotion and navigation tasks."""

from __future__ import annotations

import math
import random
from collections.abc import Mapping
from dataclasses import dataclass, field

import torch

from uerl.core.config.configspec import configspec
from uerl.core.mdp.managers.command import CommandTerm
from uerl.errors import ConfigError


@configspec
class UniformVelocityCommandCfg:
    """Declarative configuration for :class:`UniformVelocityCommand`."""

    lin_vel_x: tuple[float, float] = (-1.0, 1.0)
    lin_vel_y: tuple[float, float] = (-0.5, 0.5)
    ang_vel_z: tuple[float, float] = (-1.0, 1.0)
    heading: tuple[float, float] = (-math.pi, math.pi)
    heading_command: bool = False
    heading_control_stiffness: float = 0.5
    rel_standing_envs: float = 0.0
    rel_heading_envs: float = 1.0
    resampling_time_range: tuple[float, float] = (10.0, 10.0)
    channel_name: str = "velocity"

    def __post_init__(self) -> None:
        _validate_range(self.lin_vel_x, "lin_vel_x")
        _validate_range(self.lin_vel_y, "lin_vel_y")
        _validate_range(self.ang_vel_z, "ang_vel_z")
        _validate_range(self.heading, "heading")
        _validate_range(self.resampling_time_range, "resampling_time_range", positive=True)
        if not math.isfinite(self.heading_control_stiffness) or self.heading_control_stiffness < 0.0:
            raise ConfigError(
                f"heading_control_stiffness must be finite and non-negative, got {self.heading_control_stiffness}",
                code="CONFIG_OUT_OF_RANGE",
                path="heading_control_stiffness",
            )
        if not 0.0 <= self.rel_standing_envs <= 1.0:
            raise ConfigError(
                f"rel_standing_envs must be in [0, 1], got {self.rel_standing_envs}",
                code="CONFIG_OUT_OF_RANGE",
                path="rel_standing_envs",
            )
        if not 0.0 <= self.rel_heading_envs <= 1.0:
            raise ConfigError(
                f"rel_heading_envs must be in [0, 1], got {self.rel_heading_envs}",
                code="CONFIG_OUT_OF_RANGE",
                path="rel_heading_envs",
            )
        if not self.channel_name:
            raise ConfigError(
                "channel_name must be non-empty",
                code="CONFIG_OUT_OF_RANGE",
                path="channel_name",
            )


@dataclass(slots=True)
class UniformVelocityCommand(CommandTerm):
    """Task-agnostic planar velocity ``(vx, vy, yaw_rate)`` command term.

    Inherits :class:`CommandTerm` and implements ``CommandSource`` plus
    ``reset(mask, post_reset_state)``, ``update(state)``, ``compute(dt)``, and
    ``with_batch_size(batch_size)`` for variable-decimation resampling.
    """

    cfg: UniformVelocityCommandCfg
    batch_size: int
    device: str | torch.device = "cpu"
    run_seed: int = 0
    _velocity: torch.Tensor = field(init=False, repr=False)
    _sampled_linear: torch.Tensor = field(init=False, repr=False)
    _sampled_yaw: torch.Tensor = field(init=False, repr=False)
    _target_heading: torch.Tensor = field(init=False, repr=False)
    _is_standing: torch.Tensor = field(init=False, repr=False)
    _is_heading: torch.Tensor = field(init=False, repr=False)
    _time_left: torch.Tensor = field(init=False, repr=False)
    _episode_counts: torch.Tensor = field(init=False, repr=False)
    _resample_counts: torch.Tensor = field(init=False, repr=False)
    _sampled: torch.Tensor = field(init=False, repr=False)
    _pending_dt: float | None = field(init=False, repr=False, default=None)

    def __post_init__(self) -> None:
        if self.batch_size <= 0:
            raise ConfigError(
                f"batch_size must be positive, got {self.batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="batch_size",
            )
        self._velocity = torch.zeros((self.batch_size, 3), dtype=torch.float32, device=self.device)
        self._sampled_linear = torch.zeros((self.batch_size, 2), dtype=torch.float32, device=self.device)
        self._sampled_yaw = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._target_heading = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._is_standing = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._is_heading = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._time_left = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._episode_counts = torch.full((self.batch_size,), -1, dtype=torch.long, device=self.device)
        self._resample_counts = torch.zeros(self.batch_size, dtype=torch.long, device=self.device)
        self._sampled = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._pending_dt = None

    @property
    def command(self) -> torch.Tensor:
        """Return the current ``(batch_size, 3)`` velocity command tensor."""

        return self._velocity

    def compute(self, dt: float) -> None:
        """Queue control interval ``dt`` for the next state-coupled update."""

        self.note_control_dt(dt)

    def with_batch_size(self, batch_size: int) -> UniformVelocityCommand:
        """Return a copy sized to ``batch_size`` (or ``self`` when unchanged)."""

        if batch_size == self.batch_size:
            return self
        return UniformVelocityCommand(
            cfg=self.cfg,
            batch_size=batch_size,
            device=self.device,
            run_seed=self.run_seed,
        )

    def channels(self) -> Mapping[str, int]:
        return {self.cfg.channel_name: 3}

    def current(self) -> Mapping[str, torch.Tensor]:
        return {self.cfg.channel_name: self._velocity}

    def note_control_dt(self, dt: float) -> None:
        """Record the completed control interval consumed by the next ``update``."""

        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"control frame dt must be finite and non-negative, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="dt",
            )
        self._pending_dt = float(dt)

    def reset(
        self,
        mask: torch.Tensor | None = None,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> None:
        """Resample commands for Slots selected by boolean ``mask``."""

        reset_mask = (
            torch.ones(self.batch_size, dtype=torch.bool, device=self.device)
            if mask is None
            else mask.to(device=self.device, dtype=torch.bool).reshape(-1)
        )
        if int(reset_mask.shape[0]) != self.batch_size:
            raise ConfigError(
                f"reset_mask length {reset_mask.shape[0]} != batch_size {self.batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="reset_mask",
            )
        self._pending_dt = None
        if post_reset_state is None:
            self._sampled[reset_mask] = False
            self._velocity[reset_mask] = 0.0
            self._time_left[reset_mask] = 0.0
            return
        if bool(reset_mask.any()):
            self._sample_rows(reset_mask, new_episode=True)
            self._sampled[reset_mask] = True
        self.update(post_reset_state)

    def update(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        """Advance resample timers and recompute heading-derived yaw rates."""

        dt = self._pending_dt
        self._pending_dt = None
        if dt is not None and bool(self._sampled.any()):
            self._time_left -= dt
            expired = self._sampled & (self._time_left <= 0.0)
            if bool(expired.any()):
                self._sample_rows(expired, new_episode=False)

        vx = torch.where(self._is_standing, torch.zeros_like(self._sampled_linear[:, 0]), self._sampled_linear[:, 0])
        vy = torch.where(self._is_standing, torch.zeros_like(self._sampled_linear[:, 1]), self._sampled_linear[:, 1])
        yaw = self._sampled_yaw
        if self.cfg.heading_command and bool(self._is_heading.any()):
            pose = _find_body_pose(raw_state)
            if pose is None:
                raise ConfigError(
                    "UniformVelocityCommand with heading_command=True requires a .body_pose field in raw_state",
                    code="CONFIG_MISSING_FIELD",
                    path="raw_state.body_pose",
                )
            current_heading = _quat_heading(pose[:, 3:7].to(device=self.device))
            error = _wrap_to_pi(self._target_heading - current_heading)
            heading_yaw = torch.clamp(
                self.cfg.heading_control_stiffness * error,
                self.cfg.ang_vel_z[0],
                self.cfg.ang_vel_z[1],
            )
            yaw = torch.where(self._is_heading, heading_yaw, yaw)
        yaw = torch.where(self._is_standing, torch.zeros_like(yaw), yaw)
        self._velocity = torch.stack((vx, vy, yaw), dim=1)

    def _sample_rows(self, mask: torch.Tensor, *, new_episode: bool) -> None:
        if new_episode:
            self._episode_counts[mask] += 1
            self._resample_counts[mask] = 0
        else:
            self._resample_counts[mask] += 1
        for slot_id in torch.nonzero(mask, as_tuple=False).flatten().tolist():
            rng = random.Random(
                self.run_seed
                + 1_000_003 * slot_id
                + 97_409 * int(self._episode_counts[slot_id])
                + 17 * int(self._resample_counts[slot_id])
            )
            self._sampled_linear[slot_id, 0] = rng.uniform(*self.cfg.lin_vel_x)
            self._sampled_linear[slot_id, 1] = rng.uniform(*self.cfg.lin_vel_y)
            self._sampled_yaw[slot_id] = rng.uniform(*self.cfg.ang_vel_z)
            self._target_heading[slot_id] = rng.uniform(*self.cfg.heading)
            self._is_standing[slot_id] = rng.random() < self.cfg.rel_standing_envs
            self._is_heading[slot_id] = self.cfg.heading_command and (rng.random() < self.cfg.rel_heading_envs)
            self._time_left[slot_id] = rng.uniform(*self.cfg.resampling_time_range)


@configspec
class Pose2dCommandCfg:
    """Declarative configuration for :class:`Pose2dCommand`."""

    pos_x: tuple[float, float] = (-2.0, 2.0)
    pos_y: tuple[float, float] = (-2.0, 2.0)
    heading: tuple[float, float] = (-math.pi, math.pi)
    resampling_time_range: tuple[float, float] = (10.0, 10.0)
    channel_name: str = "pose_2d"

    def __post_init__(self) -> None:
        _validate_range(self.pos_x, "pos_x")
        _validate_range(self.pos_y, "pos_y")
        _validate_range(self.heading, "heading")
        _validate_range(self.resampling_time_range, "resampling_time_range", positive=True)
        if not self.channel_name:
            raise ConfigError(
                "channel_name must be non-empty",
                code="CONFIG_OUT_OF_RANGE",
                path="channel_name",
            )


@dataclass(slots=True)
class Pose2dCommand(CommandTerm):
    """Publish body-frame relative 2-D target pose ``(dx_b, dy_b, dheading)``."""

    cfg: Pose2dCommandCfg
    batch_size: int
    device: str | torch.device = "cpu"
    run_seed: int = 0
    _target_world: torch.Tensor = field(init=False, repr=False)
    _command_body: torch.Tensor = field(init=False, repr=False)
    _time_left: torch.Tensor = field(init=False, repr=False)
    _episode_counts: torch.Tensor = field(init=False, repr=False)
    _resample_counts: torch.Tensor = field(init=False, repr=False)
    _sampled: torch.Tensor = field(init=False, repr=False)
    _pending_dt: float | None = field(init=False, repr=False, default=None)

    def __post_init__(self) -> None:
        if self.batch_size <= 0:
            raise ConfigError(
                f"batch_size must be positive, got {self.batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="batch_size",
            )
        self._target_world = torch.zeros((self.batch_size, 3), dtype=torch.float32, device=self.device)
        self._command_body = torch.zeros((self.batch_size, 3), dtype=torch.float32, device=self.device)
        self._time_left = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._episode_counts = torch.full((self.batch_size,), -1, dtype=torch.long, device=self.device)
        self._resample_counts = torch.zeros(self.batch_size, dtype=torch.long, device=self.device)
        self._sampled = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._pending_dt = None

    @property
    def command(self) -> torch.Tensor:
        """Return the current ``(batch_size, 3)`` relative pose command tensor."""

        return self._command_body

    def compute(self, dt: float) -> None:
        """Queue control interval ``dt`` for the next state-coupled update."""

        self.note_control_dt(dt)

    def with_batch_size(self, batch_size: int) -> Pose2dCommand:
        """Return a copy sized to ``batch_size`` (or ``self`` when unchanged)."""

        if batch_size == self.batch_size:
            return self
        return Pose2dCommand(
            cfg=self.cfg,
            batch_size=batch_size,
            device=self.device,
            run_seed=self.run_seed,
        )

    def channels(self) -> Mapping[str, int]:
        return {self.cfg.channel_name: 3}

    def current(self) -> Mapping[str, torch.Tensor]:
        return {self.cfg.channel_name: self._command_body}

    def note_control_dt(self, dt: float) -> None:
        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"control frame dt must be finite and non-negative, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="dt",
            )
        self._pending_dt = float(dt)

    def reset(
        self,
        mask: torch.Tensor | None = None,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> None:
        reset_mask = (
            torch.ones(self.batch_size, dtype=torch.bool, device=self.device)
            if mask is None
            else mask.to(device=self.device, dtype=torch.bool).reshape(-1)
        )
        if int(reset_mask.shape[0]) != self.batch_size:
            raise ConfigError(
                f"reset_mask length {reset_mask.shape[0]} != batch_size {self.batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="reset_mask",
            )
        self._pending_dt = None
        if post_reset_state is None:
            self._sampled[reset_mask] = False
            self._command_body[reset_mask] = 0.0
            self._time_left[reset_mask] = 0.0
            return
        if bool(reset_mask.any()):
            self._sample_rows(reset_mask, new_episode=True)
            self._sampled[reset_mask] = True
        self.update(post_reset_state)

    def update(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        dt = self._pending_dt
        self._pending_dt = None
        if dt is not None and bool(self._sampled.any()):
            self._time_left -= dt
            expired = self._sampled & (self._time_left <= 0.0)
            if bool(expired.any()):
                self._sample_rows(expired, new_episode=False)

        pose = _find_body_pose(raw_state)
        if pose is None:
            raise ConfigError(
                "Pose2dCommand requires a .body_pose field in raw_state",
                code="CONFIG_MISSING_FIELD",
                path="raw_state.body_pose",
            )
        pose_dev = pose.to(device=self.device, dtype=torch.float32)
        dx_w = self._target_world[:, 0] - pose_dev[:, 0]
        dy_w = self._target_world[:, 1] - pose_dev[:, 1]
        yaw = _quat_heading(pose_dev[:, 3:7])
        cos_y = yaw.cos()
        sin_y = yaw.sin()
        dx_b = cos_y * dx_w + sin_y * dy_w
        dy_b = -sin_y * dx_w + cos_y * dy_w
        d_heading = _wrap_to_pi(self._target_world[:, 2] - yaw)
        self._command_body = torch.stack((dx_b, dy_b, d_heading), dim=1)

    def _sample_rows(self, mask: torch.Tensor, *, new_episode: bool) -> None:
        if new_episode:
            self._episode_counts[mask] += 1
            self._resample_counts[mask] = 0
        else:
            self._resample_counts[mask] += 1
        for slot_id in torch.nonzero(mask, as_tuple=False).flatten().tolist():
            rng = random.Random(
                self.run_seed
                + 1_000_033 * slot_id
                + 97_423 * int(self._episode_counts[slot_id])
                + 19 * int(self._resample_counts[slot_id])
            )
            self._target_world[slot_id, 0] = rng.uniform(*self.cfg.pos_x)
            self._target_world[slot_id, 1] = rng.uniform(*self.cfg.pos_y)
            self._target_world[slot_id, 2] = rng.uniform(*self.cfg.heading)
            self._time_left[slot_id] = rng.uniform(*self.cfg.resampling_time_range)


def _validate_range(bounds: tuple[float, float], path: str, *, positive: bool = False) -> None:
    low, high = float(bounds[0]), float(bounds[1])
    if not math.isfinite(low) or not math.isfinite(high) or low > high:
        raise ConfigError(
            f"{path} must be finite with low <= high, got {bounds!r}",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )
    if positive and low <= 0.0:
        raise ConfigError(
            f"{path} must be strictly positive, got {bounds!r}",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )


def _find_body_pose(raw_state: Mapping[str, torch.Tensor]) -> torch.Tensor | None:
    pose_names = [name for name in raw_state if name.endswith(".body_pose")]
    if len(pose_names) != 1:
        return None
    pose = raw_state[pose_names[0]]
    return pose.reshape(int(pose.shape[0]), -1)


def _quat_heading(rotation: torch.Tensor) -> torch.Tensor:
    x, y, z, w = rotation.unbind(dim=1)
    return torch.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y.square() + z.square()))


def _wrap_to_pi(angle: torch.Tensor) -> torch.Tensor:
    return torch.atan2(torch.sin(angle), torch.cos(angle))


__all__ = [
    "Pose2dCommand",
    "Pose2dCommandCfg",
    "UniformVelocityCommand",
    "UniformVelocityCommandCfg",
]
