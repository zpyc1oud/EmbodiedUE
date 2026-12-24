from __future__ import annotations

from dataclasses import replace
from pathlib import Path

import torch

from kinegen.assets.robots.go2 import GO2_CFG, GO2_FEET, GO2_JOINTS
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
from kinegen.tasks.go2.config import SCAN, Go2ObservationNoiseConfig, Go2TaskConfig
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
GO2_ROBOT_ID = "uerl.robot.skeletal_mesh"


def build_go2_observation_cfg(
    robot_spec: RobotSpec,
    noise: Go2ObservationNoiseConfig | None = None,
    *,
    rough: bool = False,
) -> ObservationCfg:
    defaults_by_joint = {joint.name: joint.default_position for joint in robot_spec.topology.joints}
    defaults_by_joint.update({actuator.joint: actuator.default_pos for actuator in robot_spec.actuators})
    terms = mdp.observations.compose_obs_terms(
        mdp.observations.body_pose("base"),
        mdp.observations.base_lin_vel_b("base"),
        mdp.observations.base_ang_vel_b("base"),
        mdp.observations.projected_gravity_b(),
        mdp.observations.generated_commands("velocity", 3),
        mdp.observations.joint_pos_rel(GO2_JOINTS, defaults_by_joint),
        mdp.observations.joint_vel(GO2_JOINTS),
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


def build_go2_walk_cfg(params: Go2TaskConfig, robot_spec: RobotSpec) -> DirectTaskCfg:
    base = RobotEntityCfg(body_names="base")
    feet = RobotEntityCfg(body_names=GO2_FEET)
    joints = RobotEntityCfg(joint_names=GO2_JOINTS, preserve_order=True)
    rew = params.reward
    cmd = params.command

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=mdp.terminations.contact_force_exceeds,
                params={"entity": base, "threshold_n": params.base_contact_force_threshold},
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
                func=mdp.rewards.track_lin_vel_xy,
                weight=rew.track_lin_vel_xy_exp,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "track_ang_vel_z_exp": RewTermCfg(
                func=mdp.rewards.track_ang_vel_z,
                weight=rew.track_ang_vel_z_exp,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=mdp.rewards.lin_vel_z_l2,
                weight=rew.lin_vel_z_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=mdp.rewards.ang_vel_xy_l2,
                weight=rew.ang_vel_xy_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "dof_torques_l2": RewTermCfg(
                func=mdp.rewards.joint_torque_l2,
                weight=rew.dof_torques_l2,
                time_mode="rate",
                params={"entity": joints},
            ),
            "dof_acc_l2": RewTermCfg(
                func=mdp.rewards.joint_acc_l2,
                weight=rew.dof_acc_l2,
                time_mode="rate",
                params={"entity": joints},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=rew.action_rate_l2,
                time_mode="rate",
                params={},
            ),
            "feet_air_time": RewTermCfg(
                func=mdp.rewards.FeetAirTime(),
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
            "flat_orientation_l2": RewTermCfg(
                func=mdp.rewards.flat_orientation_l2,
                weight=rew.flat_orientation_l2,
                time_mode="rate",
                params={"entity": base},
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
        observations=build_go2_observation_cfg(robot_spec, params.observation_noise, rough=params.rough),
        terminations=terminations,
        rewards=rewards,
        curriculum=None,
        terrain_config_path=None,
    )


def create_go2_task_config(rough: bool) -> Go2TaskConfig:
    cfg = Go2TaskConfig(rough=rough)
    return cfg if rough else replace(cfg, reward=replace(cfg.reward, flat_orientation_l2=-2.5, feet_air_time=0.25))


def create_go2_worker_config(rough: bool) -> WorkerConfig:
    layout = SharedWorldLayoutCfg(
        spacing_x_m=0.75, spacing_y_m=0.75, columns=64, origin_x_m=-23.625, origin_y_m=-23.625
    )
    return WorkerConfig(
        slot_count=4096,
        physics_dt=0.005,
        decimation=(4, 4),
        run_seed=42,
        robot_id=GO2_ROBOT_ID,
        robot_asset_path=GO2_CFG.asset_path,
        robot_config_path=Path("go2"),
        robot_semantics=GO2_CFG.to_robot_config(),
        environment_id=ATLAS_ID if rough else SHARED_WORLD_ENV_ID,
        inputs=(SCAN.spec,) if rough else (),
        environment_config=dict(ROUGH_ATLAS_ENV_CONFIG) if rough else layout.to_environment_config(),
    )


def create_go2_runner_config(rough: bool) -> RslRlRunnerConfig:
    name = "unitree_go2_rough" if rough else "unitree_go2_flat"
    return build_rsl_rl_ppo_cfg(
        experiment_name=name,
        max_iterations=1500 if rough else 300,
        hidden_dims=(512, 256, 128) if rough else (128, 128, 128),
        save_interval=50,
        init_std=1.0,
    )


def create_go2_curriculum_manager(
    config: DirectTaskConfig, num_envs: int, device: str, run_seed: int
) -> CurriculumManager:
    return rough_terrain_levels(
        num_envs=num_envs,
        max_episode_length_s=config.max_episode_duration_s or 20.0,
        pose_field="robot.body.base.body_pose",
        device=device,
        run_seed=run_seed,
    )


def create_go2_event_manager(
    config: DirectTaskConfig, spec: RobotSpec, *, batch_size: int, device: str | torch.device, run_seed: int
) -> EventManager:
    if not isinstance(config, Go2TaskConfig):
        raise TypeError("Go2 requires Go2TaskConfig")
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
    "GO2_ROBOT_ID",
    "SHARED_WORLD_ENV_ID",
    "build_go2_observation_cfg",
    "build_go2_walk_cfg",
    "create_go2_curriculum_manager",
    "create_go2_event_manager",
    "create_go2_runner_config",
    "create_go2_task_config",
    "create_go2_worker_config",
]
