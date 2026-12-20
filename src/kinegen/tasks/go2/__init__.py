"""Unitree Go2 velocity tracking on flat ground and the shared rough map."""

from dataclasses import replace
from functools import partial
from pathlib import Path

import torch

from ...assets.robots.go2 import GO2_CFG
from ...core.config import LoggingConfig, RslRlRunnerConfig, SessionConfig, WorkerConfig
from ...core.config.atlas import ATLAS_ID
from ...core.config.models import DirectTaskConfig
from ...core.config.robot import RobotSpec
from ...core.config.training_spec import SharedWorldLayoutCfg
from ...core.direct.robot_observation import ObservationShapeTable
from ...core.mdp.lib.curriculum import MapTerrainLevels
from ...core.mdp.lib.events import randomize_ground_friction, reset_root_state_uniform
from ...core.mdp.managers.curriculum import CurriculumManager
from ...core.mdp.managers.event import EventManager
from ...core.mdp.terms import EventCfg, EventTermCfg
from ..registry import TaskRegistration, TaskRegistry
from .config import SCAN, Go2TaskConfig
from .task import Go2Evaluator, Go2Task, format_go2_evaluation

FLAT_ID = "KineGen-Go2-Flat"
ROUGH_ID = "KineGen-Go2-Rough"
_FLAT = "uerl.environment.shared_world"
_ROBOT = "uerl.robot.skeletal_mesh"


def _config(rough: bool) -> Go2TaskConfig:
    cfg = Go2TaskConfig(rough=rough)
    return cfg if rough else replace(cfg, reward=replace(cfg.reward, flat_orientation_l2=-2.5, feet_air_time=0.25))


def _worker(rough: bool) -> WorkerConfig:
    layout = SharedWorldLayoutCfg(
        spacing_x_m=0.75, spacing_y_m=0.75, columns=64, origin_x_m=-23.625, origin_y_m=-23.625
    )
    return WorkerConfig(
        slot_count=4096,
        physics_dt=0.005,
        decimation=(4, 4),
        run_seed=42,
        robot_id=_ROBOT,
        robot_asset_path=GO2_CFG.asset_path,
        robot_config_path=Path("go2"),
        robot_semantics=GO2_CFG.to_robot_config(),
        environment_id=ATLAS_ID if rough else _FLAT,
        inputs=(SCAN.spec,) if rough else (),
        environment_config={
            "atlas.rows": 10.0,
            "atlas.columns": 20.0,
            "atlas.allow_shared_static": 1.0,
            "atlas_column": -1.0,
        }
        if rough
        else layout.to_environment_config(),
    )


def _runner(rough: bool) -> RslRlRunnerConfig:
    name = "unitree_go2_rough" if rough else "unitree_go2_flat"
    return RslRlRunnerConfig(
        rollout_length=24,
        max_iterations=1500 if rough else 300,
        device="auto",
        parameters={
            "experiment_name": name,
            "run_name": name,
            "hidden_dims": [512, 256, 128] if rough else [128] * 3,
            "activation": "elu",
            "learning_rate": 0.001,
            "gamma": 0.99,
            "lam": 0.95,
            "save_interval": 50,
            "init_std": 1.0,
            "num_learning_epochs": 5,
            "num_mini_batches": 4,
            "clip_param": 0.2,
            "entropy_coef": 0.01,
            "obs_normalization": False,
            "value_loss_coef": 1.0,
            "use_clipped_value_loss": True,
            "schedule": "adaptive",
            "desired_kl": 0.01,
            "max_grad_norm": 1.0,
        },
    )


def _task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> Go2Task:
    if not isinstance(config, Go2TaskConfig):
        raise TypeError("Go2 requires Go2TaskConfig")
    return Go2Task(config, robot_spec=robot_spec, observation_shapes=observation_shapes)


def _levels(config: DirectTaskConfig, num_envs: int, device: str, run_seed: int) -> CurriculumManager:
    return CurriculumManager(
        {
            "terrain": MapTerrainLevels(
                num_envs=num_envs,
                num_levels=10,
                terrain_size_x=8.0,
                max_episode_length_s=config.max_episode_duration_s or 20.0,
                max_init_terrain_level=5,
                pose_field="robot.body.base.body_pose",
                device=device,
                seed=run_seed,
            )
        }
    )


def _events(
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
                "spawn": EventTermCfg(
                    func=reset_root_state_uniform,
                    mode="reset",
                    params={
                        "robot_spec": spec,
                        "pose_range": {"x": (-0.5, 0.5), "y": (-0.5, 0.5), "yaw": (-3.14, 3.14)},
                    },
                ),
            }
        ),
        spec,
        batch_size=batch_size,
        device=device,
        generator=torch.Generator().manual_seed(run_seed),
    )


_TASKS = tuple(
    TaskRegistration(
        task_id=ROUGH_ID if rough else FLAT_ID,
        task_version="1.0.0",
        environment_id=ATLAS_ID if rough else _FLAT,
        robot_id=_ROBOT,
        task_factory=_task,
        worker_config_factory=partial(_worker, rough),
        task_config_factory=partial(_config, rough),
        runner_config_factory=partial(_runner, rough),
        session_config=SessionConfig(map_path="/Game/Go2Rough/L_Go2Rough" if rough else "/Game/Maps/NewMap"),
        logging_config=LoggingConfig(),
        curriculum_factory=_levels if rough else None,
        event_manager_factory=_events,
        evaluation_factory=Go2Evaluator,
        evaluation_formatter=format_go2_evaluation,
    )
    for rough in (False, True)
)


def register_go2(registry: TaskRegistry) -> None:
    for registration in _TASKS:
        registry.register(registration)
