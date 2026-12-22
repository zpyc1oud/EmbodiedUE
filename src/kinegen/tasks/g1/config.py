from __future__ import annotations

import math
from dataclasses import dataclass, field

from ...core.config.models import DirectTaskConfig
from ...core.inputs import HeightMap

SCAN = HeightMap().resolve("height_map", attachment="torso_link")


@dataclass(frozen=True, slots=True)
class G1CommandConfig:
    lin_vel_x_min: float = 0.0
    lin_vel_x_max: float = 1.0
    lin_vel_y_min: float = 0.0
    lin_vel_y_max: float = 0.0
    ang_vel_z_min: float = -1.0
    ang_vel_z_max: float = 1.0
    heading_min: float = -math.pi
    heading_max: float = math.pi
    heading_command: bool = True
    heading_control_stiffness: float = 0.5
    standing_probability: float = 0.02
    resampling_time_s: float = 10.0


@dataclass(frozen=True, slots=True)
class G1ObservationNoiseConfig:
    lin_vel_b: float = 0.1
    ang_vel_b: float = 0.2
    gravity_b: float = 0.05
    joint_pos_rel: float = 0.01
    joint_vel: float = 1.5
    terrain: float = 0.1


@dataclass(frozen=True, slots=True)
class G1EventConfig:
    static_friction_min: float = 0.8
    static_friction_max: float = 0.8
    dynamic_friction_min: float = 0.6
    dynamic_friction_max: float = 0.6


@dataclass(frozen=True, slots=True)
class G1RewardConfig:
    track_lin_vel_xy_exp: float = 2.0
    track_ang_vel_z_exp: float = 1.5
    tracking_std: float = 0.5
    lin_vel_z_l2: float = 0.0
    ang_vel_xy_l2: float = -0.05
    flat_orientation_l2: float = -1.0
    base_height_l2: float = -2.0
    is_alive: float = 0.5
    dof_torques_l2: float = -1.5e-7
    dof_acc_l2: float = -1.25e-7
    action_rate_l2: float = -0.005
    termination_penalty: float = -200.0
    feet_air_time: float = 1.0
    feet_slide: float = -0.25
    dof_pos_limits: float = -1.0
    joint_deviation_hip: float = -0.2
    joint_deviation_arms: float = -0.1
    joint_deviation_fingers: float = -0.05
    joint_deviation_torso: float = -0.1


@dataclass(frozen=True, slots=True)
class G1TaskConfig(DirectTaskConfig):
    rough: bool = False
    max_episode_steps: int = 0
    max_episode_duration_s: float | None = 20.0
    reference_dt_s: float | None = None
    slot_fault_reward: float = -10.0
    action_clip: float = 10.0
    torso_contact_force_threshold: float = 1.0
    foot_contact_force_threshold: float = 1.0
    min_pelvis_clearance_m: float = 0.30
    target_pelvis_height_m: float = 0.72
    max_tilt_rad: float = 1.2
    feet_air_time_threshold_s: float = 0.4
    moving_command_threshold: float = 0.1
    command: G1CommandConfig = field(default_factory=G1CommandConfig)
    observation_noise: G1ObservationNoiseConfig = field(default_factory=G1ObservationNoiseConfig)
    events: G1EventConfig = field(default_factory=G1EventConfig)
    reward: G1RewardConfig = field(default_factory=G1RewardConfig)
