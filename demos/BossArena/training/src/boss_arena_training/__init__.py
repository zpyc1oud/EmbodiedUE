"""External BossArena multi-skill training tasks for the 10.0x PhantomX Boss on L_BossArena."""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import replace

import torch

from uerl.core.config import LoggingConfig, RslRlRunnerConfig, SessionConfig
from uerl.core.config.configspec import from_mapping, to_dict
from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.models import DirectTaskConfig
from uerl.core.config.robot import RobotSpec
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

from .rewards import (
    melee_recovery_stance,
    melee_slam_impact,
    melee_windup_rear_up,
    planar_drift_l2,
    pounce_airborne_leap,
    pounce_crouch_charge,
    pounce_landing_recovery,
)
from .robot import (
    BOSS10X_ASSET_PATH,
    BOSS10X_BASE_CONTACT_THRESHOLD_N,
    BOSS10X_EXTRA_FIELD_WIDTHS,
    BOSS10X_EXTRA_STATE_DESCRIPTORS,
    BOSS10X_GAIT_CONTACT_THRESHOLD_N,
    BOSS10X_MAP_PATH,
    BOSS10X_TARGET_CLEARANCE_M,
    PHANTOMX_BOSS10X_CFG,
    PHANTOMX_FEET,
    build_boss10x_observation_cfg,
    create_boss10x_worker_config,
)

PURSUIT_TASK_ID = "UERL-BossArena-Boss10x-Pursuit-v0"
MELEE_TASK_ID = "UERL-BossArena-Boss10x-Melee-v0"
POUNCE_TASK_ID = "UERL-BossArena-Boss10x-Pounce-v0"

MELEE_CYCLE_S = 1.6
POUNCE_CYCLE_S = 2.4


def _create_pursuit_task_config() -> PhantomXTaskConfig:
    return PhantomXTaskConfig(
        max_episode_duration_s=18.0,
        reference_dt_s=0.02,
        slot_fault_reward=-10.0,
        action_clip=1.0,
        velocity_tracking_std=1.05,
        yaw_rate_tracking_std=0.50,
        gait_frequency_hz=0.75,
        track_lin_vel_xy_weight=4.0,
        track_ang_vel_z_weight=1.8,
        lin_vel_z_l2_weight=-0.40,
        ang_vel_xy_l2_weight=-0.05,
        flat_orientation_l2_weight=-2.0,
        action_rate_l2_weight=-0.035,
        dof_vel_l2_weight=-0.0005,
        dof_acc_l2_weight=-2.5e-7,
        gait_phase_contact_weight=1.0,
        heading_control_stiffness=0.5,
        max_yaw_rate=0.9,
        turn_start_distance=0.8,
        turn_completion_tolerance=0.12,
        command=PhantomXCommandConfig(
            sampling=PhantomXCommandSampling.UNIFORM_VELOCITY,
            lateral_speed_min=0.0,
            lateral_speed_max=0.0,
            initial_speed_min=0.8,
            initial_speed_max=2.0,
            post_turn_speed_min=0.8,
            post_turn_speed_max=2.0,
            heading_delta_min=-math.pi,
            heading_delta_max=math.pi,
            resampling_time_min_s=4.0,
            resampling_time_max_s=8.0,
            standing_probability=0.06,
            heading_command=False,
            yaw_rate_min=-0.9,
            yaw_rate_max=0.9,
            turn_in_place_probability=0.0,
        ),
        curriculum=PhantomXCurriculumConfig(
            window_episodes=128,
            minimum_episodes=48,
            promotion_success_rate=0.55,
            velocity_error_threshold=0.65,
        ),
        base_contact_force_threshold=BOSS10X_BASE_CONTACT_THRESHOLD_N,
        events=PhantomXTrainingEventConfig(
            static_friction_min=0.55,
            static_friction_max=1.2,
            dynamic_friction_min=0.45,
            dynamic_friction_max=1.05,
            push_velocity_min_mps=-0.45,
            push_velocity_max_mps=0.45,
            push_interval_min_s=2.5,
            push_interval_max_s=4.5,
        ),
    )


def _create_melee_task_config() -> PhantomXTaskConfig:
    return PhantomXTaskConfig(
        max_episode_duration_s=9.6,
        reference_dt_s=0.02,
        slot_fault_reward=-10.0,
        action_clip=1.0,
        velocity_tracking_std=0.45,
        yaw_rate_tracking_std=0.50,
        gait_frequency_hz=1.0 / MELEE_CYCLE_S,
        track_lin_vel_xy_weight=0.0,
        track_ang_vel_z_weight=1.2,
        lin_vel_z_l2_weight=-0.25,
        ang_vel_xy_l2_weight=-0.04,
        flat_orientation_l2_weight=-0.6,
        action_rate_l2_weight=-0.015,
        dof_vel_l2_weight=-0.0003,
        dof_acc_l2_weight=-1.5e-7,
        gait_phase_contact_weight=0.0,
        heading_control_stiffness=0.5,
        max_yaw_rate=1.0,
        turn_start_distance=0.5,
        turn_completion_tolerance=0.12,
        command=PhantomXCommandConfig(
            sampling=PhantomXCommandSampling.UNIFORM_VELOCITY,
            lateral_speed_min=0.0,
            lateral_speed_max=0.0,
            initial_speed_min=0.0,
            initial_speed_max=0.15,
            post_turn_speed_min=0.0,
            post_turn_speed_max=0.15,
            heading_delta_min=-math.pi,
            heading_delta_max=math.pi,
            resampling_time_min_s=3.2,
            resampling_time_max_s=4.8,
            standing_probability=0.5,
            heading_command=False,
            yaw_rate_min=-1.0,
            yaw_rate_max=1.0,
            turn_in_place_probability=0.0,
        ),
        curriculum=PhantomXCurriculumConfig(
            window_episodes=128,
            minimum_episodes=48,
            promotion_success_rate=0.60,
            velocity_error_threshold=1.50,
        ),
        base_contact_force_threshold=BOSS10X_BASE_CONTACT_THRESHOLD_N,
        events=PhantomXTrainingEventConfig(
            static_friction_min=0.6,
            static_friction_max=1.2,
            dynamic_friction_min=0.5,
            dynamic_friction_max=1.0,
            push_velocity_min_mps=-0.30,
            push_velocity_max_mps=0.30,
            push_interval_min_s=2.8,
            push_interval_max_s=4.5,
        ),
    )


def _create_pounce_task_config() -> PhantomXTaskConfig:
    return PhantomXTaskConfig(
        max_episode_duration_s=12.0,
        reference_dt_s=0.02,
        slot_fault_reward=-10.0,
        action_clip=1.0,
        velocity_tracking_std=1.35,
        yaw_rate_tracking_std=0.50,
        gait_frequency_hz=1.0 / POUNCE_CYCLE_S,
        track_lin_vel_xy_weight=1.4,
        track_ang_vel_z_weight=1.0,
        lin_vel_z_l2_weight=0.0,
        ang_vel_xy_l2_weight=-0.04,
        flat_orientation_l2_weight=-1.2,
        action_rate_l2_weight=-0.015,
        dof_vel_l2_weight=-0.0003,
        dof_acc_l2_weight=-1.5e-7,
        gait_phase_contact_weight=0.0,
        heading_control_stiffness=0.5,
        max_yaw_rate=0.8,
        turn_start_distance=0.8,
        turn_completion_tolerance=0.12,
        command=PhantomXCommandConfig(
            sampling=PhantomXCommandSampling.UNIFORM_VELOCITY,
            lateral_speed_min=0.0,
            lateral_speed_max=0.0,
            initial_speed_min=2.4,
            initial_speed_max=3.8,
            post_turn_speed_min=2.4,
            post_turn_speed_max=3.8,
            heading_delta_min=-math.pi,
            heading_delta_max=math.pi,
            resampling_time_min_s=4.8,
            resampling_time_max_s=7.2,
            standing_probability=0.0,
            heading_command=False,
            yaw_rate_min=-0.8,
            yaw_rate_max=0.8,
            turn_in_place_probability=0.0,
        ),
        curriculum=PhantomXCurriculumConfig(
            window_episodes=128,
            minimum_episodes=48,
            promotion_success_rate=0.55,
            velocity_error_threshold=2.20,
        ),
        base_contact_force_threshold=8000.0,
        events=PhantomXTrainingEventConfig(
            static_friction_min=0.6,
            static_friction_max=1.2,
            dynamic_friction_min=0.5,
            dynamic_friction_max=1.0,
            push_velocity_min_mps=-0.35,
            push_velocity_max_mps=0.35,
            push_interval_min_s=2.8,
            push_interval_max_s=4.5,
        ),
    )


def _build_pursuit_direct_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    base_cfg = build_phantomx_walk_cfg(params, robot_spec, control_dt=control_dt)
    terms = dict(base_cfg.rewards.terms)
    gait_term = terms["gait_phase_contact"]
    terms["gait_phase_contact"] = replace(
        gait_term,
        params={**gait_term.params, "contact_threshold": BOSS10X_GAIT_CONTACT_THRESHOLD_N},
    )
    terms["base_height_l2"] = RewTermCfg(
        func=mdp.rewards.base_height_l2,
        weight=-0.45,
        time_mode="rate",
        params={"entity": RobotEntityCfg(body_names="base_link"), "target_height_m": 1.48},
    )
    return replace(
        base_cfg,
        observations=build_boss10x_observation_cfg(
            robot_spec, gait_frequency_hz=params.gait_frequency_hz
        ),
        rewards=replace(base_cfg.rewards, terms=terms),
    )


def _build_melee_direct_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    base_cfg = build_phantomx_walk_cfg(params, robot_spec, control_dt=control_dt)
    base = RobotEntityCfg(body_names="base_link")
    front_feet = RobotEntityCfg(body_names=("tibia_rf", "tibia_lf"), preserve_order=True)
    support_feet = RobotEntityCfg(
        body_names=("tibia_rm", "tibia_rr", "tibia_lm", "tibia_lr"), preserve_order=True
    )
    all_feet = RobotEntityCfg(body_names=PHANTOMX_FEET, preserve_order=True)
    front_thighs = RobotEntityCfg(joint_names=("thigh_rf", "thigh_lf"), preserve_order=True)

    base_terms = base_cfg.rewards.terms
    terms: dict[str, RewTermCfg] = {
        "melee_windup_rear_up": RewTermCfg(
            func=melee_windup_rear_up,
            weight=4.5,
            time_mode="rate",
            params={
                "base": base,
                "front_feet": front_feet,
                "support_feet": support_feet,
                "front_thighs": front_thighs,
                "cycle_s": MELEE_CYCLE_S,
                "target_clearance_m": 1.60,
            },
        ),
        "melee_slam_impact": RewTermCfg(
            func=melee_slam_impact,
            weight=4.0,
            time_mode="rate",
            params={
                "base": base,
                "front_feet": front_feet,
                "support_feet": support_feet,
                "cycle_s": MELEE_CYCLE_S,
                "slam_force_scale_n": 12000.0,
            },
        ),
        "melee_recovery_stance": RewTermCfg(
            func=melee_recovery_stance,
            weight=1.8,
            time_mode="rate",
            params={
                "base": base,
                "all_feet": all_feet,
                "cycle_s": MELEE_CYCLE_S,
                "target_clearance_m": BOSS10X_TARGET_CLEARANCE_M,
            },
        ),
        "planar_drift_l2": RewTermCfg(
            func=planar_drift_l2,
            weight=-0.8,
            time_mode="rate",
            params={"base": base},
        ),
        "track_ang_vel_z": base_terms["track_ang_vel_z"],
        "ang_vel_xy_l2": base_terms["ang_vel_xy_l2"],
        "flat_orientation_l2": base_terms["flat_orientation_l2"],
        "action_rate_l2": base_terms["action_rate_l2"],
        "dof_vel_l2": base_terms["dof_vel_l2"],
        "dof_acc_l2": base_terms["dof_acc_l2"],
    }
    return replace(
        base_cfg,
        observations=build_boss10x_observation_cfg(
            robot_spec, gait_frequency_hz=params.gait_frequency_hz
        ),
        rewards=replace(base_cfg.rewards, terms=terms),
    )


def _build_pounce_direct_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    base_cfg = build_phantomx_walk_cfg(params, robot_spec, control_dt=control_dt)
    base = RobotEntityCfg(body_names="base_link")
    all_feet = RobotEntityCfg(body_names=PHANTOMX_FEET, preserve_order=True)

    base_terms = base_cfg.rewards.terms
    terms: dict[str, RewTermCfg] = {
        "pounce_crouch_charge": RewTermCfg(
            func=pounce_crouch_charge,
            weight=3.0,
            time_mode="rate",
            params={
                "base": base,
                "all_feet": all_feet,
                "cycle_s": POUNCE_CYCLE_S,
                "crouch_height_m": 0.75,
            },
        ),
        "pounce_airborne_leap": RewTermCfg(
            func=pounce_airborne_leap,
            weight=5.0,
            time_mode="rate",
            params={
                "base": base,
                "all_feet": all_feet,
                "cycle_s": POUNCE_CYCLE_S,
                "base_height_m": 1.40,
                "peak_gain_m": 0.85,
                "target_surge_mps": 3.0,
            },
        ),
        "pounce_landing_recovery": RewTermCfg(
            func=pounce_landing_recovery,
            weight=2.5,
            time_mode="rate",
            params={
                "base": base,
                "all_feet": all_feet,
                "cycle_s": POUNCE_CYCLE_S,
                "target_clearance_m": BOSS10X_TARGET_CLEARANCE_M,
            },
        ),
        "track_lin_vel_xy": base_terms["track_lin_vel_xy"],
        "track_ang_vel_z": base_terms["track_ang_vel_z"],
        "ang_vel_xy_l2": base_terms["ang_vel_xy_l2"],
        "flat_orientation_l2": base_terms["flat_orientation_l2"],
        "action_rate_l2": base_terms["action_rate_l2"],
        "dof_vel_l2": base_terms["dof_vel_l2"],
        "dof_acc_l2": base_terms["dof_acc_l2"],
    }
    return replace(
        base_cfg,
        observations=build_boss10x_observation_cfg(
            robot_spec, gait_frequency_hz=params.gait_frequency_hz
        ),
        rewards=replace(base_cfg.rewards, terms=terms),
    )


def _create_runner_config(run_name: str, *, max_iterations: int) -> RslRlRunnerConfig:
    validated = from_mapping(
        RslRlRunnerParametersCfg,
        {
            "experiment_name": "phantomx_boss10x",
            "run_name": run_name,
            "hidden_dims": [256, 256, 128],
            "activation": "elu",
            "obs_normalization": True,
            "obs_groups": {"actor": ["policy"], "critic": ["critic"]},
            "learning_rate": 0.0005,
            "desired_kl": 0.025,
            "num_learning_epochs": 4,
            "num_mini_batches": 4,
            "gamma": 0.993987975909269,
            "lam": 0.969692783213135,
            "init_std": 0.45,
            "entropy_coef": 0.002,
            "algorithm_class_name": "uerl.training.rsl_rl.time_aware_ppo:TimeAwarePPO",
        },
    )
    return RslRlRunnerConfig(
        rollout_length=40,
        max_iterations=max_iterations,
        device="auto",
        parameters=to_dict(validated),
    )


def _make_task_factory(
    cfg_builder: Callable[[PhantomXTaskConfig, RobotSpec, float], DirectTaskCfg],
) -> Callable[..., PhantomXTask]:
    def _create_task(
        config: DirectTaskConfig,
        *,
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> PhantomXTask:
        control_dt = 0.005 * 7
        return PhantomXTask(
            config,
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=64,
            device="cpu",
            cfg_builder=lambda params, spec: cfg_builder(params, spec, control_dt),
            extra_state=BOSS10X_EXTRA_STATE_DESCRIPTORS,
            observation_shapes=observation_shapes,
            extra_field_widths=BOSS10X_EXTRA_FIELD_WIDTHS,
        )

    return _create_task


def _create_boss10x_curriculum_manager(
    config: DirectTaskConfig, num_envs: int, device: str, run_seed: int
) -> CurriculumManager:
    task_config = PhantomXTaskConfig.from_direct(config)
    return create_phantomx_curriculum(
        task_config.curriculum,
        task_config.command,
        num_envs=num_envs,
        device=device,
        run_seed=run_seed,
    )


def _create_boss10x_event_manager(
    config: DirectTaskConfig,
    spec: RobotSpec,
    *,
    batch_size: int,
    device: str | torch.device,
    run_seed: int,
) -> EventManager:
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


def _make_registration(
    *,
    task_id: str,
    run_name: str,
    max_iterations: int,
    task_config_factory: Callable[[], PhantomXTaskConfig],
    cfg_builder: Callable[[PhantomXTaskConfig, RobotSpec, float], DirectTaskCfg],
) -> TaskRegistration:
    return TaskRegistration(
        task_id=task_id,
        task_version=PHANTOMX_TASK_VERSION,
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        task_factory=_make_task_factory(cfg_builder),
        worker_config_factory=lambda: create_boss10x_worker_config(slot_count=64),
        task_config_factory=task_config_factory,
        runner_config_factory=lambda: _create_runner_config(
            run_name, max_iterations=max_iterations
        ),
        session_config=SessionConfig(map_path=BOSS10X_MAP_PATH),
        logging_config=LoggingConfig(),
        curriculum_factory=_create_boss10x_curriculum_manager,
        evaluation_factory=PhantomXEvaluator,
        evaluation_formatter=format_phantomx_evaluation,
        event_manager_factory=_create_boss10x_event_manager,
    )


def create_pursuit_registration() -> TaskRegistration:
    """Register the 10x PhantomX terrain Pursuit skill on ``L_BossArena``."""

    return _make_registration(
        task_id=PURSUIT_TASK_ID,
        run_name="boss10x_pursuit",
        max_iterations=240,
        task_config_factory=_create_pursuit_task_config,
        cfg_builder=lambda params, spec, dt: _build_pursuit_direct_cfg(params, spec, control_dt=dt),
    )


def create_melee_registration() -> TaskRegistration:
    """Register the 10x PhantomX front-leg MeleeAttack skill on ``L_BossArena``."""

    return _make_registration(
        task_id=MELEE_TASK_ID,
        run_name="boss10x_melee",
        max_iterations=200,
        task_config_factory=_create_melee_task_config,
        cfg_builder=lambda params, spec, dt: _build_melee_direct_cfg(params, spec, control_dt=dt),
    )


def create_pounce_registration() -> TaskRegistration:
    """Register the 10x PhantomX airborne Pounce skill on ``L_BossArena``."""

    return _make_registration(
        task_id=POUNCE_TASK_ID,
        run_name="boss10x_pounce",
        max_iterations=200,
        task_config_factory=_create_pounce_task_config,
        cfg_builder=lambda params, spec, dt: _build_pounce_direct_cfg(params, spec, control_dt=dt),
    )


__all__ = [
    "BOSS10X_ASSET_PATH",
    "BOSS10X_MAP_PATH",
    "MELEE_TASK_ID",
    "PHANTOMX_BOSS10X_CFG",
    "POUNCE_TASK_ID",
    "PURSUIT_TASK_ID",
    "create_melee_registration",
    "create_pounce_registration",
    "create_pursuit_registration",
]
