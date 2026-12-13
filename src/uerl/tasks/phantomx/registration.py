"""Register the PhantomX walking task in the explicit Python registry."""

from __future__ import annotations

import torch

from ...core.config import LoggingConfig, RslRlRunnerConfig, SessionConfig, WorkerConfig
from ...core.config.models import DirectTaskConfig
from ...core.config.robot import RobotSpec
from ...core.direct.curriculum import CurriculumManager
from ...core.direct.robot_observation import ObservationShapeTable
from ...core.mdp.lib.events import push_root, randomize_ground_friction
from ...core.mdp.managers.event import EventManager
from ...core.mdp.terms import EventCfg, EventTermCfg
from ..registry.models import TaskRegistration
from ..registry.tasks import TaskRegistry
from .config import (
    PHANTOMX_ENVIRONMENT_ID,
    PHANTOMX_ROBOT_ID,
    PHANTOMX_TASK_ID,
    PHANTOMX_TASK_VERSION,
    PhantomXTaskConfig,
    load_phantomx_training_config,
)
from .curriculum import create_phantomx_curriculum
from .evaluation import PhantomXEvaluator, format_phantomx_evaluation
from .task import PhantomXTask


def create_phantomx_task_config() -> PhantomXTaskConfig:
    return load_phantomx_training_config().task


def create_phantomx_worker_config() -> WorkerConfig:
    return load_phantomx_training_config().worker


def create_phantomx_runner_config() -> RslRlRunnerConfig:
    return load_phantomx_training_config().runner


def create_phantomx_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> PhantomXTask:
    worker = create_phantomx_worker_config()
    return PhantomXTask(
        config,
        robot_spec=robot_spec,
        control_dt=worker.physics_dt * worker.decimation[1],
        batch_size=worker.slot_count,
        observation_shapes=observation_shapes,
    )


def create_phantomx_curriculum_manager(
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


def create_phantomx_event_manager(
    config: DirectTaskConfig,
    spec: RobotSpec,
    *,
    batch_size: int,
    device: str | torch.device,
    run_seed: int,
) -> EventManager:
    """Apply friction at startup and root velocity pushes during training."""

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


def create_phantomx_registration() -> TaskRegistration:
    return TaskRegistration(
        task_id=PHANTOMX_TASK_ID,
        task_version=PHANTOMX_TASK_VERSION,
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        task_factory=create_phantomx_task,
        worker_config_factory=create_phantomx_worker_config,
        task_config_factory=create_phantomx_task_config,
        runner_config_factory=create_phantomx_runner_config,
        session_config=SessionConfig(map_path="/Game/Maps/NewMap"),
        logging_config=LoggingConfig(),
        curriculum_factory=create_phantomx_curriculum_manager,
        evaluation_factory=PhantomXEvaluator,
        evaluation_formatter=format_phantomx_evaluation,
        event_manager_factory=create_phantomx_event_manager,
    )


def register_phantomx(registry: TaskRegistry) -> None:
    registry.register(create_phantomx_registration())


__all__ = [
    "create_phantomx_registration",
    "create_phantomx_runner_config",
    "create_phantomx_curriculum_manager",
    "create_phantomx_task",
    "create_phantomx_task_config",
    "create_phantomx_worker_config",
    "register_phantomx",
]
