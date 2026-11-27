"""External BossArena training package for the 3.0x Giant PhantomX Boss."""

from __future__ import annotations

import math
from collections.abc import Mapping, Sequence
from dataclasses import replace
from importlib.resources import files
from math import ceil, hypot
from typing import cast

import torch
import yaml

from uerl.assets.robots.base import (
    ActuatorGroupCfg,
    ResetTargetCfg,
    RobotAssetCfg,
    RobotInitStateCfg,
)
from uerl.assets.robots.phantomx import PHANTOMX_CFG
from uerl.core.config import LoggingConfig, RslRlRunnerConfig, SessionConfig, WorkerConfig
from uerl.core.config.configspec import from_mapping, to_dict
from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.models import DirectTaskConfig
from uerl.core.config.robot import ResetTargetType, RobotSpec
from uerl.core.config.terrain_spec import parse_terrain_config
from uerl.core.config.training_spec import RslRlRunnerParametersCfg
from uerl.core.direct.curriculum import CurriculumManager
from uerl.core.direct.robot_observation import ObservationShapeTable
from uerl.core.direct.task import DirectTaskCfg
from uerl.core.mdp import lib as mdp
from uerl.core.mdp.lib.events import push_root, randomize_ground_friction
from uerl.core.mdp.managers.event import EventManager
from uerl.core.mdp.terms import EventCfg, EventTermCfg, RewTermCfg
from uerl.tasks.phantomx import (
    PHANTOMX_ENVIRONMENT_ID,
    PHANTOMX_ROBOT_ID,
    PHANTOMX_TASK_VERSION,
    PhantomXTask,
    PhantomXTaskConfig,
)
from uerl.tasks.phantomx.composed import build_phantomx_walk_cfg
from uerl.tasks.phantomx.config import (
    PhantomXCommandConfig,
    PhantomXCommandSampling,
    PhantomXCurriculumConfig,
    PhantomXTrainingEventConfig,
)
from uerl.tasks.phantomx.curriculum import create_phantomx_curriculum
from uerl.tasks.phantomx.evaluation import PhantomXEvaluator, format_phantomx_evaluation
from uerl.tasks.registry import TaskRegistration

TASK_ID = "UERL-BossArena-PhantomX3x-v0"
BOSS_ASSET_PATH = "/Game/BossDemo/Robot/SK_PhantomX_Boss.SK_PhantomX_Boss"
BOSS_GAIT_CONTACT_THRESHOLD_N = 6.0
BOSS_TARGET_CLEARANCE_M = 0.44
BOSS_BASE_HEIGHT_L2_WEIGHT = -3.0
BOSS_SHARED_SPAWN_SPAN_M = 22.0
BOSS_TERRAIN_SCAN_REACH_M = hypot(2.0, 0.6)

# Physically scaled from 1x PhantomX (S=3.0, M=27x) with damped PD headroom for 42.2 kg Chaos stability.
PHANTOMX_BOSS_CFG = RobotAssetCfg(
    name="phantomx_boss",
    asset_path=BOSS_ASSET_PATH,
    joint_names=PHANTOMX_CFG.joint_names,
    body_names=PHANTOMX_CFG.body_names,
    init_state=RobotInitStateCfg(
        root_height_m=0.44,
        joint_pos={"c1_.*": 0.0, "thigh_.*": 0.15, "tibia_.*": -0.30},
    ),
    actuators=(
        ActuatorGroupCfg(
            joint_names=".*",
            target_mode="position",
            stiffness=720.0,
            damping=30.0,
            effort_limit=260.0,
            action_scale=0.45,
        ),
    ),
    observations=PHANTOMX_CFG.observations,
    reset=(
        ResetTargetCfg(
            target_type=ResetTargetType.ROOT_POSE,
            lower=(0.0, 0.0, 0.44, 0.0, 0.0, 0.0, 1.0),
            upper=(0.0, 0.0, 0.44, 0.0, 0.0, 0.0, 1.0),
            stream_id="reset.phantomx_boss.root_pose",
        ),
        ResetTargetCfg(
            target_type=ResetTargetType.JOINT_POSITION,
            joint_names=".*",
            distribution_type="constant",
            lower=0.0,
            upper=0.0,
            stream_id="reset.phantomx_boss.{joint}",
        ),
    ),
)


def create_boss_task_config() -> PhantomXTaskConfig:
    """Create the 3.0x Giant PhantomX Boss pursuit + stagger-recovery config."""

    return PhantomXTaskConfig(
        max_episode_duration_s=20.0,
        reference_dt_s=0.02,
        slot_fault_reward=-10.0,
        action_clip=1.0,
        velocity_tracking_std=0.50,
        yaw_rate_tracking_std=0.45,
        gait_frequency_hz=1.25,
        track_lin_vel_xy_weight=2.0,
        track_ang_vel_z_weight=1.2,
        lin_vel_z_l2_weight=-0.8,
        ang_vel_xy_l2_weight=-0.05,
        flat_orientation_l2_weight=-2.0,
        action_rate_l2_weight=-0.08,
        dof_vel_l2_weight=-0.002,
        dof_acc_l2_weight=-5.0e-7,
        gait_phase_contact_weight=1.5,
        heading_control_stiffness=0.5,
        max_yaw_rate=0.85,
        turn_start_distance=0.5,
        turn_completion_tolerance=0.1,
        command=PhantomXCommandConfig(
            sampling=PhantomXCommandSampling.STAGED,
            lateral_speed_min=0.0,
            lateral_speed_max=0.0,
            initial_speed_min=0.6,
            initial_speed_max=1.35,
            post_turn_speed_min=0.6,
            post_turn_speed_max=1.35,
            heading_delta_min=-math.pi,
            heading_delta_max=math.pi,
            resampling_time_min_s=4.0,
            resampling_time_max_s=8.0,
            standing_probability=0.08,
            heading_command=True,
            yaw_rate_min=-0.85,
            yaw_rate_max=0.85,
            turn_in_place_probability=0.0,
        ),
        curriculum=PhantomXCurriculumConfig(
            window_episodes=128,
            minimum_episodes=64,
            promotion_success_rate=0.50,
            velocity_error_threshold=0.70,
        ),
        base_contact_force_threshold=30.0,
        events=PhantomXTrainingEventConfig(
            static_friction_min=0.6,
            static_friction_max=1.2,
            dynamic_friction_min=0.45,
            dynamic_friction_max=1.0,
            push_velocity_min_mps=-0.35,
            push_velocity_max_mps=0.35,
            push_interval_min_s=2.5,
            push_interval_max_s=4.0,
        ),
    )


def build_boss_direct_task_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    """Build DirectTaskCfg adding 3.0x contact threshold and stance height L2 reward."""

    base_cfg = build_phantomx_walk_cfg(params, robot_spec, control_dt=control_dt)
    terms = dict(base_cfg.rewards.terms)
    gait_term = terms["gait_phase_contact"]
    terms["gait_phase_contact"] = replace(
        gait_term,
        params={**gait_term.params, "contact_threshold": BOSS_GAIT_CONTACT_THRESHOLD_N},
    )
    terms["base_height_l2"] = RewTermCfg(
        func=mdp.rewards.base_height_l2,
        weight=BOSS_BASE_HEIGHT_L2_WEIGHT,
        time_mode="rate",
        params={
            "entity": RobotEntityCfg(body_names="base_link"),
            "target_height_m": BOSS_TARGET_CLEARANCE_M,
        },
    )
    return replace(
        base_cfg,
        rewards=replace(base_cfg.rewards, terms=terms),
    )


def load_boss_terrain_config() -> Mapping[str, object]:
    """Load the Boss rough-terrain curriculum profile."""

    raw = yaml.safe_load(files(__package__).joinpath("boss_terrain.yaml").read_text(encoding="utf-8"))
    return parse_terrain_config(raw)


def _expand_boss_terrain_patch(
    terrain_config: Mapping[str, object],
    task: PhantomXTaskConfig,
) -> Mapping[str, object]:
    max_speed = max(task.command.initial_speed_max, task.command.post_turn_speed_max)
    duration = float(task.max_episode_duration_s or 20.0)
    tiers = cast(Sequence[Mapping[str, object]], terrain_config["tiers"])
    raster_width = max(
        float(cast(float, cast(Mapping[str, object], tier["params"])["horizontal_scale"]))
        for tier in tiers
    )
    required_half_span = max_speed * duration + BOSS_TERRAIN_SCAN_REACH_M + raster_width
    required_patch_span = BOSS_SHARED_SPAWN_SPAN_M + 2.0 * required_half_span
    border_width = float(cast(float, terrain_config["border_width"]))
    base_cell_size = cast(Sequence[float], terrain_config["cell_size"])
    cell_size = [
        max(float(base_cell_size[axis]), ceil(required_patch_span - 2.0 * border_width))
        for axis in range(2)
    ]
    return {**terrain_config, "cell_size": cell_size}


def create_boss_worker_config() -> WorkerConfig:
    """Spawn 128 isolated Boss slots on a shared continuous terrain atlas."""

    task = create_boss_task_config()
    terrain_config = _expand_boss_terrain_patch(load_boss_terrain_config(), task)
    columns = 16
    rows = 8
    spacing_x = BOSS_SHARED_SPAWN_SPAN_M / float(columns - 1)
    spacing_y = BOSS_SHARED_SPAWN_SPAN_M / float(rows - 1)
    origin = -0.5 * BOSS_SHARED_SPAWN_SPAN_M
    return WorkerConfig(
        slot_count=128,
        physics_dt=0.005,
        decimation=(1, 7),
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        environment_config={
            "environment.spacing_x_m": spacing_x,
            "environment.spacing_y_m": spacing_y,
            "environment.columns": float(columns),
            "environment.origin_x_m": origin,
            "environment.origin_y_m": origin,
            "environment.trace_start_z_m": 10.0,
            "environment.trace_depth_m": 20.0,
        },
        robot_asset_path=BOSS_ASSET_PATH,
        robot_config_path=None,
        robot_semantics=PHANTOMX_BOSS_CFG.to_robot_config(),
        robot_config={},
        terrain_config=dict(terrain_config),
        run_seed=0,
    )


def create_boss_runner_config() -> RslRlRunnerConfig:
    """Build RSL-RL PPO hyperparameters for the 3.0x Boss."""

    validated = from_mapping(
        RslRlRunnerParametersCfg,
        {
            "experiment_name": "phantomx_boss",
            "run_name": "phantomx_boss_3x",
            "hidden_dims": [128, 128, 128],
            "activation": "elu",
            "learning_rate": 0.0003,
            "gamma": 0.993987975909269,
            "lam": 0.969692783213135,
            "init_std": 0.25,
            "entropy_coef": 0.001,
            "algorithm_class_name": "uerl.training.rsl_rl.time_aware_ppo:TimeAwarePPO",
        },
    )
    return RslRlRunnerConfig(
        rollout_length=40,
        max_iterations=500,
        device="auto",
        parameters=to_dict(validated),
    )


def create_boss_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> PhantomXTask:
    """Create the 3.0x Boss DirectTask."""

    control_dt = 0.005 * 7
    return PhantomXTask(
        config,
        robot_spec=robot_spec,
        control_dt=control_dt,
        batch_size=128,
        device="cpu",
        cfg_builder=lambda params, spec: build_boss_direct_task_cfg(
            params, spec, control_dt=control_dt
        ),
        observation_shapes=observation_shapes,
    )


def create_boss_curriculum_manager(
    config: DirectTaskConfig, num_envs: int, device: str, run_seed: int
) -> CurriculumManager:
    """Build the command curriculum manager for the Boss task."""

    task_config = PhantomXTaskConfig.from_direct(config)
    return create_phantomx_curriculum(
        task_config.curriculum,
        task_config.command,
        num_envs=num_envs,
        device=device,
        run_seed=run_seed,
    )


def create_boss_event_manager(
    config: DirectTaskConfig,
    spec: RobotSpec,
    *,
    batch_size: int,
    device: str | torch.device,
    run_seed: int,
) -> EventManager:
    """Randomize ground friction and apply heavy ballistic-scale root pushes."""

    task = PhantomXTaskConfig.from_direct(config)
    events = task.events
    generator = torch.Generator(device="cpu")
    generator.manual_seed(run_seed)
    return EventManager(
        EventCfg(
            terms={
                "ground_friction": EventTermCfg(
                    func=randomize_ground_friction,
                    mode="startup",
                    params={
                        "static_range": (events.static_friction_min, events.static_friction_max),
                        "dynamic_range": (events.dynamic_friction_min, events.dynamic_friction_max),
                    },
                ),
                "root_push": EventTermCfg(
                    func=push_root,
                    mode="interval",
                    interval_range_s=(events.push_interval_min_s, events.push_interval_max_s),
                    params={
                        "velocity_range_mps": (
                            events.push_velocity_min_mps,
                            events.push_velocity_max_mps,
                        ),
                    },
                ),
            }
        ),
        spec,
        batch_size=batch_size,
        device=device,
        generator=generator,
    )


def create_registration() -> TaskRegistration:
    """Entry point registered under ``uerl.tasks`` for the BossArena demo."""

    return TaskRegistration(
        task_id=TASK_ID,
        task_version=PHANTOMX_TASK_VERSION,
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        task_factory=create_boss_task,
        worker_config_factory=create_boss_worker_config,
        task_config_factory=create_boss_task_config,
        runner_config_factory=create_boss_runner_config,
        session_config=SessionConfig(map_path="/Engine/Maps/Entry"),
        logging_config=LoggingConfig(),
        curriculum_factory=create_boss_curriculum_manager,
        evaluation_factory=PhantomXEvaluator,
        evaluation_formatter=format_phantomx_evaluation,
        event_manager_factory=create_boss_event_manager,
    )


__all__ = [
    "BOSS_ASSET_PATH",
    "PHANTOMX_BOSS_CFG",
    "TASK_ID",
    "build_boss_direct_task_cfg",
    "create_boss_runner_config",
    "create_boss_task",
    "create_boss_task_config",
    "create_boss_worker_config",
    "create_registration",
]
