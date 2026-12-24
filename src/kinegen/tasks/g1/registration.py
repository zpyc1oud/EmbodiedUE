from __future__ import annotations

from functools import partial

from kinegen.core.config import LoggingConfig, SessionConfig
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.tasks.g1.config import G1TaskConfig
from kinegen.tasks.g1.env_cfg import (
    G1_ROBOT_ID,
    SHARED_WORLD_ENV_ID,
    create_g1_curriculum_manager,
    create_g1_event_manager,
    create_g1_runner_config,
    create_g1_task_config,
    create_g1_worker_config,
)
from kinegen.tasks.g1.task import G1Evaluator, G1Task, format_g1_evaluation
from kinegen.tasks.locomotion import ATLAS_ID, rough_atlas_session_config
from kinegen.tasks.registry import TaskRegistration, TaskRegistry

FLAT_ID = "KineGen-G1-Flat"
ROUGH_ID = "KineGen-G1-Rough"
G1_FLAT_TASK_ID = FLAT_ID
G1_ROUGH_TASK_ID = ROUGH_ID


def create_g1_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
) -> G1Task:
    if not isinstance(config, G1TaskConfig):
        raise TypeError("G1 requires G1TaskConfig")
    return G1Task(config, robot_spec=robot_spec, observation_shapes=observation_shapes)


def create_g1_registration(rough: bool) -> TaskRegistration:
    return TaskRegistration(
        task_id=ROUGH_ID if rough else FLAT_ID,
        task_version="1.0.0",
        environment_id=ATLAS_ID if rough else SHARED_WORLD_ENV_ID,
        robot_id=G1_ROBOT_ID,
        task_factory=create_g1_task,
        worker_config_factory=partial(create_g1_worker_config, rough),
        task_config_factory=partial(create_g1_task_config, rough),
        runner_config_factory=partial(create_g1_runner_config, rough),
        session_config=rough_atlas_session_config() if rough else SessionConfig(map_path="/Game/Maps/NewMap"),
        logging_config=LoggingConfig(),
        curriculum_factory=create_g1_curriculum_manager if rough else None,
        event_manager_factory=create_g1_event_manager,
        evaluation_factory=G1Evaluator,
        evaluation_formatter=format_g1_evaluation,
    )


_G1_REGISTRATIONS = (create_g1_registration(False), create_g1_registration(True))


def register_g1(registry: TaskRegistry) -> None:
    for registration in _G1_REGISTRATIONS:
        registry.register(registration)


__all__ = [
    "FLAT_ID",
    "G1_FLAT_TASK_ID",
    "G1_ROUGH_TASK_ID",
    "ROUGH_ID",
    "create_g1_registration",
    "create_g1_task",
    "register_g1",
]
