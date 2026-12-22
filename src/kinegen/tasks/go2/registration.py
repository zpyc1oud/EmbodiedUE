from __future__ import annotations

from functools import partial

from kinegen.core.config import LoggingConfig, SessionConfig
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.tasks.go2.config import Go2TaskConfig
from kinegen.tasks.go2.env_cfg import (
    GO2_ROBOT_ID,
    SHARED_WORLD_ENV_ID,
    create_go2_curriculum_manager,
    create_go2_event_manager,
    create_go2_runner_config,
    create_go2_task_config,
    create_go2_worker_config,
)
from kinegen.tasks.go2.task import Go2Evaluator, Go2Task, format_go2_evaluation
from kinegen.tasks.locomotion import ATLAS_ID, rough_atlas_session_config
from kinegen.tasks.registry import TaskRegistration, TaskRegistry

FLAT_ID = "KineGen-Go2-Flat"
ROUGH_ID = "KineGen-Go2-Rough"
GO2_FLAT_TASK_ID = FLAT_ID
GO2_ROUGH_TASK_ID = ROUGH_ID


def create_go2_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> Go2Task:
    if not isinstance(config, Go2TaskConfig):
        raise TypeError("Go2 requires Go2TaskConfig")
    return Go2Task(config, robot_spec=robot_spec, observation_shapes=observation_shapes)


def create_go2_registration(rough: bool) -> TaskRegistration:
    return TaskRegistration(
        task_id=ROUGH_ID if rough else FLAT_ID,
        task_version="1.0.0",
        environment_id=ATLAS_ID if rough else SHARED_WORLD_ENV_ID,
        robot_id=GO2_ROBOT_ID,
        task_factory=create_go2_task,
        worker_config_factory=partial(create_go2_worker_config, rough),
        task_config_factory=partial(create_go2_task_config, rough),
        runner_config_factory=partial(create_go2_runner_config, rough),
        session_config=rough_atlas_session_config() if rough else SessionConfig(map_path="/Game/Maps/NewMap"),
        logging_config=LoggingConfig(),
        curriculum_factory=create_go2_curriculum_manager if rough else None,
        event_manager_factory=create_go2_event_manager,
        evaluation_factory=Go2Evaluator,
        evaluation_formatter=format_go2_evaluation,
    )


_GO2_REGISTRATIONS = (create_go2_registration(False), create_go2_registration(True))


def register_go2(registry: TaskRegistry) -> None:
    for registration in _GO2_REGISTRATIONS:
        registry.register(registration)


__all__ = [
    "FLAT_ID",
    "GO2_FLAT_TASK_ID",
    "GO2_ROUGH_TASK_ID",
    "ROUGH_ID",
    "create_go2_registration",
    "create_go2_task",
    "register_go2",
]
