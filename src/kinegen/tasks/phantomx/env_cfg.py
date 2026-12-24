from __future__ import annotations

from dataclasses import replace
from functools import lru_cache
from typing import TYPE_CHECKING

import torch

if TYPE_CHECKING:
    from kinegen.core.direct.robot_observation import ObservationShapeTable
    from kinegen.tasks.phantomx.task import PhantomXRoughTask

from kinegen.core.config import RslRlRunnerConfig, WorkerConfig
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import ObservationConfig, ObsType, RobotSpec
from kinegen.core.direct.task import DirectTaskCfg
from kinegen.core.inputs import HeightMap
from kinegen.core.mdp import lib as mdp
from kinegen.core.mdp.managers.curriculum import CurriculumManager
from kinegen.core.mdp.managers.event import EventManager
from kinegen.core.mdp.terms import (
    ActionCfg,
    CurriculumCfg,
    CurrTermCfg,
    DoneTermCfg,
    EventCfg,
    GaussianNoiseCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
)
from kinegen.tasks.locomotion import (
    ATLAS_ID,
    ROUGH_ATLAS_ENV_CONFIG,
    build_planar_locomotion_interface,
    build_position_action_cfg,
    build_rsl_rl_ppo_cfg,
    rough_atlas_session_config,
    rough_spawn_event,
    rough_terrain_levels,
    tile_complete_mask,
)
from kinegen.tasks.phantomx.config import (
    PHANTOMX_CONTROL_FRAME_DT_SCALE,
    PHANTOMX_FEET,
    PHANTOMX_JOINTS,
    PHANTOMX_POSE_FIELD,
    PhantomXCommandSampling,
    PhantomXObservationNoiseConfig,
    PhantomXTaskConfig,
    PhantomXTrainingConfig,
    load_phantomx_training_config,
)
from kinegen.tasks.phantomx.curriculum import PhantomXCommandCurriculum
from kinegen.tasks.registry import TaskRegistration

PHANTOMX_ROUGH_TASK_ID = "KineGen-PhantomX-Rough"
PHANTOMX_ROUGH_SCAN = HeightMap().resolve("height_map")


def build_phantomx_observation_cfg(
    robot_spec: RobotSpec,
    *,
    gait_frequency_hz: float = 2.0,
    observation_noise: PhantomXObservationNoiseConfig | None = None,
    height_field: str | None = None,
) -> ObservationCfg:
    noise = PhantomXObservationNoiseConfig() if observation_noise is None else observation_noise
    defaults_by_joint = {joint.name: joint.default_position for joint in robot_spec.topology.joints}
    defaults_by_joint.update({actuator.joint: actuator.default_pos for actuator in robot_spec.actuators})
    terms = mdp.observations.compose_obs_terms(
        mdp.observations.body_pose("base_link"),
        mdp.observations.base_lin_vel_b(
            "base_link",
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.lin_vel_b)),
        ),
        mdp.observations.base_ang_vel_b(
            "base_link",
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.ang_vel_b)),
        ),
        mdp.observations.projected_gravity_b(
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.gravity_b)),
        ),
        mdp.observations.generated_commands("velocity", 3),
        {
            "terrain": ObsTermCfg(
                op="select",
                params={"field": "robot.body.base_link.terrain_height"},
            ),
            "clearance": ObsTermCfg(
                op="select",
                params={"field": "robot.body.base_link.ground_clearance"},
            ),
        },
        mdp.observations.body_contacts(PHANTOMX_FEET),
        mdp.observations.joint_pos_rel(
            PHANTOMX_JOINTS,
            defaults_by_joint,
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.joint_pos_rel)),
        ),
        mdp.observations.joint_vel(
            PHANTOMX_JOINTS,
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.joint_vel)),
        ),
        mdp.observations.last_action(width=len(robot_spec.actuators)),
        {
            "control_frame_dt": ObsTermCfg(op="control_frame_dt", params={"scale": PHANTOMX_CONTROL_FRAME_DT_SCALE}),
            "gait_phase": ObsTermCfg(op="phase_clock", params={"frequency_hz": float(gait_frequency_hz)}),
        },
    )

    if height_field is not None:
        terms["joint_vel"] = replace(terms["joint_vel"], scale=0.05)
        for key in ("terrain", "clearance", "control_frame_dt", "gait_phase"):
            del terms[key]
        terms["scan_clearance"] = ObsTermCfg(op="select", params={"field": height_field})
        terms["terrain"] = ObsTermCfg(op="offset", inputs=("scan_clearance",), params={"bias": -0.5}, clip=(-1.0, 1.0))
        rough_members = (
            "lin_vel_b",
            "ang_vel_b",
            "gravity_b",
            "velocity_cmd",
            "joint_pos_rel",
            "joint_vel",
            "prev_action",
            "contacts",
            "terrain",
        )
        return ObservationCfg(
            groups={
                "policy": ObsGroupCfg(terms=terms, members=rough_members, enable_corruption=False),
                "critic": ObsGroupCfg(terms={}, members=rough_members, enable_corruption=False),
            }
        )

    policy_members = (
        "lin_vel_b",
        "ang_vel_b",
        "gravity_b",
        "velocity_cmd",
        "terrain",
        "clearance",
        "contacts",
        "joint_pos_rel",
        "joint_vel",
        "prev_action",
        "control_frame_dt",
        "gait_phase",
    )

    critic_terms: dict[str, ObsTermCfg] = {}
    contact_force_slots: list[str] = []
    for index, obs in enumerate(robot_spec.observations):
        if obs.type is not ObsType.CONTACT_FORCE:
            continue
        prefix = "robot.body" if obs.target_kind == "body" else "robot.joint"
        slot = f"critic_contact_force_{index}"
        critic_terms[slot] = ObsTermCfg(
            op="select",
            params={"field": f"{prefix}.{obs.target}.contact_force"},
        )
        contact_force_slots.append(slot)
    critic_members: tuple[str, ...]
    if contact_force_slots:
        if len(contact_force_slots) == 1:
            critic_members = (*policy_members, contact_force_slots[0])
        else:
            critic_terms["critic_contact_forces"] = ObsTermCfg(
                op="concat",
                inputs=tuple(contact_force_slots),
            )
            critic_members = (*policy_members, "critic_contact_forces")
    else:
        critic_members = policy_members

    return ObservationCfg(
        groups={
            "policy": ObsGroupCfg(terms=terms, members=policy_members, enable_corruption=True),
            "critic": ObsGroupCfg(terms=critic_terms, members=critic_members, enable_corruption=False),
        }
    )


def build_phantomx_action_cfg(robot_spec: RobotSpec, *, action_clip: float) -> ActionCfg:
    return build_position_action_cfg(robot_spec, action_clip=action_clip)


def build_phantomx_walk_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    height_field: str | None = None,
) -> DirectTaskCfg:
    base = RobotEntityCfg(body_names="base_link")
    tripod_a = RobotEntityCfg(body_names=("tibia_rf", "tibia_lm", "tibia_rr"))
    tripod_b = RobotEntityCfg(body_names=("tibia_lf", "tibia_rm", "tibia_lr"))
    joints = RobotEntityCfg(joint_names=tuple(PHANTOMX_JOINTS))

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=mdp.terminations.contact_force_exceeds,
                params={"entity": base, "threshold_n": params.base_contact_force_threshold},
            ),
            "timeout": DoneTermCfg(
                func=mdp.terminations.time_out_seconds,
                time_out=True,
                params={"max_seconds": params.max_episode_duration_s or 0.0},
            ),
        }
    )

    rewards = RewardCfg(
        reference_dt_s=params.reference_dt_s,
        terms={
            "track_lin_vel_xy": RewTermCfg(
                func=mdp.rewards.track_lin_vel_xy,
                weight=params.track_lin_vel_xy_weight,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": params.velocity_tracking_std},
            ),
            "track_ang_vel_z": RewTermCfg(
                func=mdp.rewards.track_ang_vel_z,
                weight=params.track_ang_vel_z_weight,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": params.yaw_rate_tracking_std},
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=mdp.rewards.lin_vel_z_l2,
                weight=params.lin_vel_z_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=mdp.rewards.ang_vel_xy_l2,
                weight=params.ang_vel_xy_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "flat_orientation_l2": RewTermCfg(
                func=mdp.rewards.flat_orientation_l2,
                weight=params.flat_orientation_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=params.action_rate_l2_weight,
                time_mode="rate",
                params={},
            ),
            "dof_vel_l2": RewTermCfg(
                func=mdp.rewards.joint_vel_l2,
                weight=params.dof_vel_l2_weight,
                time_mode="rate",
                params={"entity": joints},
            ),
            "dof_acc_l2": RewTermCfg(
                func=mdp.rewards.joint_acc_l2,
                weight=params.dof_acc_l2_weight,
                time_mode="rate",
                params={"entity": joints},
            ),
            "gait_phase_contact": RewTermCfg(
                func=mdp.rewards.gait_phase_contact,
                weight=params.gait_phase_contact_weight,
                time_mode="rate",
                params={
                    "group_a": tripod_a,
                    "group_b": tripod_b,
                    "command_channel": "velocity",
                    "frequency_hz": params.gait_frequency_hz,
                    "contact_semantic": "contact_force",
                    "contact_threshold": 0.25,
                },
            ),
        },
    )

    max_lin = max(params.command.initial_speed_max, params.command.post_turn_speed_max)
    max_lat = max(abs(params.command.lateral_speed_min), abs(params.command.lateral_speed_max))
    max_yaw = max(params.max_yaw_rate, abs(params.command.yaw_rate_min), abs(params.command.yaw_rate_max))
    return DirectTaskCfg(
        task=params,
        actions=build_phantomx_action_cfg(robot_spec, action_clip=params.action_clip),
        observations=build_phantomx_observation_cfg(
            robot_spec,
            gait_frequency_hz=params.gait_frequency_hz,
            observation_noise=params.observation_noise,
            height_field=height_field,
        ),
        terminations=terminations,
        rewards=rewards,
        curriculum=CurriculumCfg(terms={"command": CurrTermCfg(term_class=PhantomXCommandCurriculum, params={})}),
        control_interface=build_planar_locomotion_interface(
            lin_x_range=(-max_lin if max_lin else 0.0, max_lin),
            lin_y_range=(-max_lat if max_lat else 0.0, max_lat),
            ang_z_range=(-max_yaw if max_yaw else 0.0, max_yaw),
        ),
    )


@lru_cache(maxsize=1)
def _base_phantomx_training_config() -> PhantomXTrainingConfig:
    return load_phantomx_training_config()


def create_phantomx_rough_task_config() -> PhantomXTaskConfig:
    base = _base_phantomx_training_config().task
    return replace(
        base,
        slot_fault_reward=-0.5,
        track_lin_vel_xy_weight=1.65,
        track_ang_vel_z_weight=0.135,
        lin_vel_z_l2_weight=-0.6,
        ang_vel_xy_l2_weight=-0.021,
        action_rate_l2_weight=-0.017,
        dof_acc_l2_weight=-3.2e-7,
        velocity_tracking_std=0.5,
        flat_orientation_l2_weight=-0.18,
        dof_vel_l2_weight=0.0,
        gait_phase_contact_weight=0.0,
        command=replace(
            base.command,
            sampling=PhantomXCommandSampling.UNIFORM_VELOCITY,
            initial_speed_min=0.25,
            initial_speed_max=0.55,
            post_turn_speed_min=0.25,
            post_turn_speed_max=0.55,
            lateral_speed_min=-0.08,
            lateral_speed_max=0.08,
            yaw_rate_min=-0.12,
            yaw_rate_max=0.12,
            heading_command=False,
            standing_probability=0.0,
            resampling_time_min_s=20.0,
            resampling_time_max_s=20.0,
        ),
    )


def create_phantomx_rough_worker_config() -> WorkerConfig:
    worker = _base_phantomx_training_config().worker
    robot = worker.robot_semantics
    if robot is None:
        raise ValueError("PhantomX Rough requires robot semantics")
    actuators = tuple(replace(a, action_scale=0.445) for a in robot.actuators)
    feet = tuple(ObservationConfig(ObsType.BODY_POSE, foot, "body") for foot in PHANTOMX_FEET)
    return replace(
        worker,
        robot_semantics=replace(robot, actuators=actuators, observations=robot.observations + feet),
        environment_id=ATLAS_ID,
        environment_config=dict(ROUGH_ATLAS_ENV_CONFIG),
        inputs=(PHANTOMX_ROUGH_SCAN.spec,),
        slot_count=1024,
        decimation=(4, 4),
        run_seed=114107,
    )


def create_phantomx_rough_runner_config() -> RslRlRunnerConfig:
    base = _base_phantomx_training_config().runner
    return build_rsl_rl_ppo_cfg(
        experiment_name="phantomx_rough",
        run_name="phantomx_rough",
        max_iterations=1500,
        hidden_dims=(512, 256, 128),
        rollout_length=24,
        device=base.device,
        save_interval=25,
        init_std=0.35,
        obs_normalization=False,
        extra_parameters={
            **base.parameters,
            "experiment_name": "phantomx_rough",
            "run_name": "phantomx_rough",
            "hidden_dims": [512, 256, 128],
            "num_mini_batches": 4,
            "num_learning_epochs": 5,
            "learning_rate": 0.001,
            "entropy_coef": 0.01,
            "gamma": 0.99,
            "lam": 0.95,
            "init_std": 0.35,
            "save_interval": 25,
            "obs_normalization": False,
        },
    )


def phantomx_tile_complete(xy: torch.Tensor) -> torch.Tensor:
    return tile_complete_mask(xy, edge_margin_m=0.03)


def create_phantomx_rough_curriculum(
    config: DirectTaskConfig, num_envs: int, device: str, run_seed: int
) -> CurriculumManager:
    duration = PhantomXTaskConfig.from_direct(config).max_episode_duration_s
    if duration is None:
        raise ValueError("Rough terrain progression requires an episode duration")
    return rough_terrain_levels(
        num_envs=num_envs,
        device=device,
        run_seed=run_seed,
        max_episode_length_s=duration,
        pose_field=PHANTOMX_POSE_FIELD,
        completion=phantomx_tile_complete,
    )


def create_phantomx_rough_events(
    config: DirectTaskConfig, spec: RobotSpec, *, batch_size: int, device: str | torch.device, run_seed: int
) -> EventManager:
    del config
    return EventManager(
        EventCfg(terms={"spawn": rough_spawn_event(spec)}),
        spec,
        batch_size=batch_size,
        device=device,
        generator=torch.Generator().manual_seed(run_seed),
    )


def _create_phantomx_rough_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> PhantomXRoughTask:
    from kinegen.tasks.phantomx.task import PhantomXRoughTask

    worker = create_phantomx_rough_worker_config()
    return PhantomXRoughTask(
        config,
        robot_spec=robot_spec,
        observation_shapes=observation_shapes,
        control_dt=worker.physics_dt * worker.decimation[0],
        batch_size=worker.slot_count,
    )


def create_phantomx_rough_registration(walk: TaskRegistration) -> TaskRegistration:
    return replace(
        walk,
        task_id=PHANTOMX_ROUGH_TASK_ID,
        environment_id=ATLAS_ID,
        task_factory=_create_phantomx_rough_task,
        worker_config_factory=create_phantomx_rough_worker_config,
        task_config_factory=create_phantomx_rough_task_config,
        runner_config_factory=create_phantomx_rough_runner_config,
        session_config=rough_atlas_session_config(),
        curriculum_factory=create_phantomx_rough_curriculum,
        event_manager_factory=create_phantomx_rough_events,
    )


__all__ = [
    "PHANTOMX_POSE_FIELD",
    "PHANTOMX_ROUGH_SCAN",
    "PHANTOMX_ROUGH_TASK_ID",
    "build_phantomx_action_cfg",
    "build_phantomx_observation_cfg",
    "build_phantomx_walk_cfg",
    "create_phantomx_rough_curriculum",
    "create_phantomx_rough_events",
    "create_phantomx_rough_registration",
    "create_phantomx_rough_runner_config",
    "create_phantomx_rough_task_config",
    "create_phantomx_rough_worker_config",
    "phantomx_tile_complete",
]
