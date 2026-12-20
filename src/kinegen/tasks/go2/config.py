"""Unitree Go2 locomotion settings."""

from __future__ import annotations

import math
from dataclasses import dataclass, field

from ...core.config.models import DirectTaskConfig
from ...core.inputs import HeightMap

SCAN = HeightMap().resolve("height_map")


@dataclass(frozen=True, slots=True)
class Go2CommandConfig:
    """Isaac-Lab-matched uniform planar velocity and heading command settings."""

    lin_vel_x_min: float = -1.0
    lin_vel_x_max: float = 1.0
    lin_vel_y_min: float = -1.0
    lin_vel_y_max: float = 1.0
    ang_vel_z_min: float = -1.0
    ang_vel_z_max: float = 1.0
    heading_min: float = -math.pi
    heading_max: float = math.pi
    heading_command: bool = True
    heading_control_stiffness: float = 0.5
    standing_probability: float = 0.02
    resampling_time_s: float = 10.0


@dataclass(frozen=True, slots=True)
class Go2ObservationNoiseConfig:
    """Training-only additive uniform noise amplitudes matching Isaac Lab Go2."""

    lin_vel_b: float = 0.1
    ang_vel_b: float = 0.2
    gravity_b: float = 0.05
    joint_pos_rel: float = 0.01
    joint_vel: float = 1.5
    terrain: float = 0.1


@dataclass(frozen=True, slots=True)
class Go2EventConfig:
    """Training-only startup friction."""

    static_friction_min: float = 0.8
    static_friction_max: float = 0.8
    dynamic_friction_min: float = 0.6
    dynamic_friction_max: float = 0.6


@dataclass(frozen=True, slots=True)
class Go2RewardConfig:
    """Isaac-Lab-matched Go2 locomotion reward weights (rates per second)."""

    track_lin_vel_xy_exp: float = 1.5
    track_ang_vel_z_exp: float = 0.75
    tracking_std: float = 0.5
    lin_vel_z_l2: float = -2.0
    ang_vel_xy_l2: float = -0.05
    dof_torques_l2: float = -0.0002
    dof_acc_l2: float = -2.5e-7
    action_rate_l2: float = -0.01
    feet_air_time: float = 0.01
    flat_orientation_l2: float = 0.0


@dataclass(frozen=True, slots=True)
class Go2TaskConfig(DirectTaskConfig):
    """Hold Go2 locomotion reward, command, noise, event, and termination config."""

    rough: bool = False
    max_episode_steps: int = 0
    max_episode_duration_s: float | None = 20.0
    reference_dt_s: float | None = None
    slot_fault_reward: float = -10.0
    action_clip: float = 10.0
    base_contact_force_threshold: float = 1.0
    foot_contact_force_threshold: float = 1.0
    feet_air_time_threshold_s: float = 0.5
    moving_command_threshold: float = 0.1
    command: Go2CommandConfig = field(default_factory=Go2CommandConfig)
    observation_noise: Go2ObservationNoiseConfig = field(default_factory=Go2ObservationNoiseConfig)
    events: Go2EventConfig = field(default_factory=Go2EventConfig)
    reward: Go2RewardConfig = field(default_factory=Go2RewardConfig)
