from __future__ import annotations

from dataclasses import replace
from pathlib import Path

import torch

from kinegen.assets.robots.g1 import G1_CFG, G1_FEET, G1_JOINTS
from kinegen.core.config import RslRlRunnerConfig, WorkerConfig
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.config.training_spec import SharedWorldLayoutCfg
from kinegen.core.direct.task import DirectTaskCfg
from kinegen.core.mdp import lib as mdp
from kinegen.core.mdp.lib.events import randomize_ground_friction
from kinegen.core.mdp.managers.curriculum import CurriculumManager
from kinegen.core.mdp.managers.event import EventManager
from kinegen.core.mdp.terms import (
    DoneTermCfg,
    EventCfg,
    EventTermCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
    UniformNoiseCfg,
)
from kinegen.tasks.g1.config import SCAN, G1CommandConfig, G1ObservationNoiseConfig, G1RewardConfig, G1TaskConfig
from kinegen.tasks.locomotion import (
    ATLAS_ID,
    ROUGH_ATLAS_ENV_CONFIG,
    build_planar_locomotion_interface,
    build_position_action_cfg,
    build_rsl_rl_ppo_cfg,
    rough_spawn_event,
    rough_terrain_levels,
)

SHARED_WORLD_ENV_ID = "uerl.environment.shared_world"
G1_ROBOT_ID = "uerl.robot.skeletal_mesh"

_HIP_DEVIATION_JOINTS = (
    "left_hip_yaw_joint",
    "right_hip_yaw_joint",
    "left_hip_roll_joint",
    "right_hip_roll_joint",
)
_ARM_DEVIATION_JOINTS = (
    "left_shoulder_pitch_joint",
    "right_shoulder_pitch_joint",
    "left_shoulder_roll_joint",
    "right_shoulder_roll_joint",
    "left_shoulder_yaw_joint",
    "right_shoulder_yaw_joint",
    "left_elbow_pitch_joint",
    "right_elbow_pitch_joint",
    "left_elbow_roll_joint",
    "right_elbow_roll_joint",
)
_FINGER_DEVIATION_JOINTS = (
    "left_five_joint",
    "left_three_joint",
    "left_zero_joint",
    "right_five_joint",
    "right_three_joint",
    "right_zero_joint",
    "left_six_joint",
    "left_four_joint",
    "left_one_joint",
    "right_six_joint",
    "right_four_joint",
    "right_one_joint",
    "left_two_joint",
    "right_two_joint",
)
_ANKLE_JOINTS = (
    "left_ankle_pitch_joint",
    "right_ankle_pitch_joint",
    "left_ankle_roll_joint",
    "right_ankle_roll_joint",
)
_FLAT_EFFORT_JOINTS = (
    "left_hip_pitch_joint",
    "right_hip_pitch_joint",
    "left_hip_roll_joint",
    "right_hip_roll_joint",
    "left_hip_yaw_joint",
    "right_hip_yaw_joint",
    "left_knee_joint",
    "right_knee_joint",
)
_ROUGH_TORQUE_JOINTS = (*_FLAT_EFFORT_JOINTS, *_ANKLE_JOINTS)


def build_g1_observation_cfg(
    robot_spec: RobotSpec,
    noise: G1ObservationNoiseConfig | None = None,
    *,
    rough: bool = False,
) -> ObservationCfg:
    defaults_by_joint = {joint.name: joint.default_position for joint in robot_spec.topology.joints}
    defaults_by_joint.update({actuator.joint: actuator.default_pos for actuator in robot_spec.actuators})
    terms = mdp.observations.compose_obs_terms(
        mdp.observations.body_pose("pelvis"),
        mdp.observations.base_lin_vel_b("pelvis"),
        mdp.observations.base_ang_vel_b("pelvis"),
        mdp.observations.projected_gravity_b(),
        mdp.observations.generated_commands("velocity", 3),
        mdp.observations.joint_pos_rel(G1_JOINTS, defaults_by_joint),
        mdp.observations.joint_vel(G1_JOINTS),
        mdp.observations.last_action(width=len(robot_spec.actuators)),
    )
    if rough:
        terms["clearance"] = ObsTermCfg(op="select", params={"field": SCAN.fields[0].name})
        terms["terrain"] = ObsTermCfg(op="offset", inputs=("clearance",), params={"bias": -0.5}, clip=(-1.0, 1.0))

    members = (
        "lin_vel_b",
        "ang_vel_b",
        "gravity_b",
        "velocity_cmd",
        "joint_pos_rel",
        "joint_vel",
        "prev_action",
        *(("terrain",) if rough else ()),
    )
    if noise is not None:
        for name in ("lin_vel_b", "ang_vel_b", "gravity_b", "joint_pos_rel", "joint_vel", "terrain"):
            if name not in terms:
                continue
            amp = getattr(noise, name)
            if amp > 0:
                terms[name] = replace(terms[name], noise=UniformNoiseCfg(-amp, amp, operation="add"))
    return ObservationCfg(
        groups={"policy": ObsGroupCfg(terms=terms, members=members, enable_corruption=noise is not None)}
    )


def build_g1_walk_cfg(params: G1TaskConfig, robot_spec: RobotSpec) -> DirectTaskCfg:
    pelvis = RobotEntityCfg(body_names="pelvis")
    torso = RobotEntityCfg(body_names="torso_link")
    feet = RobotEntityCfg(body_names=G1_FEET, preserve_order=True)
    ankles = RobotEntityCfg(joint_names=_ANKLE_JOINTS, preserve_order=True)
    hip_dev = RobotEntityCfg(joint_names=_HIP_DEVIATION_JOINTS, preserve_order=True)
    arm_dev = RobotEntityCfg(joint_names=_ARM_DEVIATION_JOINTS, preserve_order=True)
    finger_dev = RobotEntityCfg(joint_names=_FINGER_DEVIATION_JOINTS, preserve_order=True)
    torso_dev = RobotEntityCfg(joint_names="torso_joint")
    torque_joints = RobotEntityCfg(
        joint_names=_ROUGH_TORQUE_JOINTS if params.rough else _FLAT_EFFORT_JOINTS,
        preserve_order=True,
    )
    acc_joints = RobotEntityCfg(joint_names=_FLAT_EFFORT_JOINTS, preserve_order=True)
    rew = params.reward
    cmd = params.command

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=mdp.terminations.contact_force_exceeds,
                params={"entity": torso, "threshold_n": params.torso_contact_force_threshold},
            ),
            "bad_orientation": DoneTermCfg(
                func=mdp.terminations.bad_orientation,
                params={"entity": pelvis, "limit_rad": params.max_tilt_rad},
            ),
            "pelvis_low": DoneTermCfg(
                func=mdp.terminations.ground_clearance_below,
                params={"entity": pelvis, "minimum_m": params.min_pelvis_clearance_m},
            ),
            "timeout": DoneTermCfg(
                func=mdp.terminations.time_out_seconds,
                time_out=True,
                params={"max_seconds": params.max_episode_duration_s or 20.0},
            ),
        }
    )

    rewards = RewardCfg(
        reference_dt_s=1.0,
        terms={
            "track_lin_vel_xy_exp": RewTermCfg(
                func=mdp.rewards.track_lin_vel_xy_yaw_frame,
                weight=rew.track_lin_vel_xy_exp,
                time_mode="rate",
                params={"entity": pelvis, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "track_ang_vel_z_exp": RewTermCfg(
                func=mdp.rewards.track_ang_vel_z_world,
                weight=rew.track_ang_vel_z_exp,
                time_mode="rate",
                params={"entity": pelvis, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=mdp.rewards.lin_vel_z_l2,
                weight=rew.lin_vel_z_l2,
                time_mode="rate",
                params={"entity": pelvis},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=mdp.rewards.ang_vel_xy_l2,
                weight=rew.ang_vel_xy_l2,
                time_mode="rate",
                params={"entity": pelvis},
            ),
            "flat_orientation_l2": RewTermCfg(
                func=mdp.rewards.flat_orientation_l2,
                weight=rew.flat_orientation_l2,
                time_mode="rate",
                params={"entity": pelvis},
            ),
            "base_height_l2": RewTermCfg(
                func=mdp.rewards.base_height_l2,
                weight=rew.base_height_l2,
                time_mode="rate",
                params={"entity": pelvis, "target_height_m": params.target_pelvis_height_m},
            ),
            "is_alive": RewTermCfg(
                func=mdp.rewards.is_alive,
                weight=rew.is_alive,
                consumes_terminations=True,
                time_mode="rate",
                params={},
            ),
            "dof_torques_l2": RewTermCfg(
                func=mdp.rewards.joint_torque_l2,
                weight=rew.dof_torques_l2,
                time_mode="rate",
                params={"entity": torque_joints},
            ),
            "dof_acc_l2": RewTermCfg(
                func=mdp.rewards.joint_acc_l2,
                weight=rew.dof_acc_l2,
                time_mode="rate",
                params={"entity": acc_joints},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=rew.action_rate_l2,
                time_mode="rate",
                params={},
            ),
            "termination_penalty": RewTermCfg(
                func=mdp.rewards.is_terminated,
                weight=rew.termination_penalty,
                consumes_terminations=True,
                time_mode="rate",
                params={},
            ),
            "feet_air_time": RewTermCfg(
                func=mdp.rewards.BipedFeetAirTime(),
                weight=rew.feet_air_time,
                time_mode="rate",
                params={
                    "entity": feet,
                    "threshold_s": params.feet_air_time_threshold_s,
                    "command_channel": "velocity",
                    "command_threshold": params.moving_command_threshold,
                    "contact_threshold": params.foot_contact_force_threshold,
                },
            ),
            "feet_slide": RewTermCfg(
                func=mdp.rewards.feet_slide,
                weight=rew.feet_slide,
                time_mode="rate",
                params={
                    "entity": feet,
                    "contact_threshold": params.foot_contact_force_threshold,
                },
            ),
            "dof_pos_limits": RewTermCfg(
                func=mdp.rewards.joint_pos_limits,
                weight=rew.dof_pos_limits,
                time_mode="rate",
                params={"entity": ankles, "soft_limit_factor": 0.9},
            ),
            "joint_deviation_hip": RewTermCfg(
                func=mdp.rewards.joint_deviation_l1,
                weight=rew.joint_deviation_hip,
                time_mode="rate",
                params={"entity": hip_dev},
            ),
            "joint_deviation_arms": RewTermCfg(
                func=mdp.rewards.joint_deviation_l1,
                weight=rew.joint_deviation_arms,
                time_mode="rate",
                params={"entity": arm_dev},
            ),
            "joint_deviation_fingers": RewTermCfg(
                func=mdp.rewards.joint_deviation_l1,
                weight=rew.joint_deviation_fingers,
                time_mode="rate",
                params={"entity": finger_dev},
            ),
            "joint_deviation_torso": RewTermCfg(
                func=mdp.rewards.joint_deviation_l1,
                weight=rew.joint_deviation_torso,
                time_mode="rate",
                params={"entity": torso_dev},
            ),
        },
    )

    return DirectTaskCfg(
        task=params,
        control_interface=build_planar_locomotion_interface(
            lin_x_range=(cmd.lin_vel_x_min, cmd.lin_vel_x_max),
            lin_y_range=(cmd.lin_vel_y_min, cmd.lin_vel_y_max),
            ang_z_range=(cmd.ang_vel_z_min, cmd.ang_vel_z_max),
        ),
        actions=build_position_action_cfg(robot_spec, action_clip=params.action_clip),
        observations=build_g1_observation_cfg(robot_spec, params.observation_noise, rough=params.rough),
        terminations=terminations,
        rewards=rewards,
        curriculum=None,
        terrain_config_path=None,
    )


def create_g1_task_config(rough: bool) -> G1TaskConfig:
    if rough:
        return G1TaskConfig(rough=True)
    return G1TaskConfig(
        rough=False,
        command=replace(G1CommandConfig(), lin_vel_y_min=-0.5, lin_vel_y_max=0.5),
        reward=replace(
            G1RewardConfig(),
            track_lin_vel_xy_exp=1.0,
            track_ang_vel_z_exp=1.0,
            lin_vel_z_l2=-0.2,
            dof_torques_l2=-2.0e-6,
            dof_acc_l2=-1.0e-7,
            feet_air_time=0.75,
            feet_slide=-0.1,
            joint_deviation_hip=-0.1,
        ),
    )


def create_g1_worker_config(rough: bool) -> WorkerConfig:
    layout = SharedWorldLayoutCfg(
        spacing_x_m=1.25, spacing_y_m=1.25, columns=64, origin_x_m=-39.375, origin_y_m=-39.375
    )
    return WorkerConfig(
        slot_count=4096,
        physics_dt=0.005,
        decimation=(4, 4),
        run_seed=42,
        robot_id=G1_ROBOT_ID,
        robot_asset_path=G1_CFG.asset_path,
        robot_config_path=Path("g1"),
        robot_semantics=G1_CFG.to_robot_config(),
        environment_id=ATLAS_ID if rough else SHARED_WORLD_ENV_ID,
        inputs=(SCAN.spec,) if rough else (),
        environment_config=dict(ROUGH_ATLAS_ENV_CONFIG) if rough else layout.to_environment_config(),
    )


def create_g1_runner_config(rough: bool) -> RslRlRunnerConfig:
    name = "unitree_g1_rough" if rough else "unitree_g1_flat"
    return build_rsl_rl_ppo_cfg(
        experiment_name=name,
        max_iterations=1500 if rough else 500,
        hidden_dims=(512, 256, 128) if rough else (256, 128, 128),
        save_interval=50,
        init_std=0.8,
        entropy_coef=0.002,
        obs_normalization=True,
    )


def create_g1_curriculum_manager(
    config: DirectTaskConfig, num_envs: int, device: str, run_seed: int
) -> CurriculumManager:
    return rough_terrain_levels(
        num_envs=num_envs,
        max_episode_length_s=config.max_episode_duration_s or 20.0,
        pose_field="robot.body.pelvis.body_pose",
        device=device,
        run_seed=run_seed,
    )


def create_g1_event_manager(
    config: DirectTaskConfig, spec: RobotSpec, *, batch_size: int, device: str | torch.device, run_seed: int
) -> EventManager:
    if not isinstance(config, G1TaskConfig):
        raise TypeError("G1 requires G1TaskConfig")
    e = config.events
    return EventManager(
        EventCfg(
            terms={
                "friction": EventTermCfg(
                    func=randomize_ground_friction,
                    mode="startup",
                    params={
                        "static_range": (e.static_friction_min, e.static_friction_max),
                        "dynamic_range": (e.dynamic_friction_min, e.dynamic_friction_max),
                    },
                ),
                "spawn": rough_spawn_event(spec, yaw_limit=3.14),
            }
        ),
        spec,
        batch_size=batch_size,
        device=device,
        generator=torch.Generator().manual_seed(run_seed),
    )


__all__ = [
    "G1_ROBOT_ID",
    "SHARED_WORLD_ENV_ID",
    "build_g1_observation_cfg",
    "build_g1_walk_cfg",
    "create_g1_curriculum_manager",
    "create_g1_event_manager",
    "create_g1_runner_config",
    "create_g1_task_config",
    "create_g1_worker_config",
]
