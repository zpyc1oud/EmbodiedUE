"""Expose framework-independent Direct runtime primitives."""

from __future__ import annotations

import importlib
from typing import TYPE_CHECKING, Any

from .capabilities import CapabilityOperation, CapabilityStatus, TaskCapabilities, TaskCapability
from .robot_action import ROBOT_ACTUATOR_TARGET_FIELD, resolve_robot_actions, robot_actuator_action_schema
from .robot_observation import (
    ROBOT_CONTACT_OBSERVATION_FRAME,
    ROBOT_JOINT_OBSERVATION_FRAME,
    ROBOT_OBSERVATION_FRAME,
    ROBOT_OBSERVATION_SOURCE,
    ObservationShapeTable,
    robot_observation_schema,
    validate_robot_shape_agreement,
)
from .termination import TerminationEvaluator, TerminationTerm, combine_termination_terms
from .types import (
    InitialState,
    PhysicalCommandBatch,
    PostResetState,
    SessionSchema,
    StateBatch,
    StepContext,
    TerminationResult,
    TransitionState,
)

if TYPE_CHECKING:
    from .curriculum import CurriculumManager, CurriculumStep, CurriculumTerm, TerrainCurriculum
    from .env import KineGenDirectEnv
    from .manager_task import ManagerBasedTask, ManagerBasedTaskCfg
    from .session import DirectSession
    from .task import (
        CommandSource,
        CurriculumBindableCommandSource,
        DirectTask,
        DirectTaskCfg,
        EmptyCommandSource,
    )

_LAZY_EXPORTS: dict[str, str] = {
    "CurriculumManager": ".curriculum",
    "CurriculumStep": ".curriculum",
    "CurriculumTerm": ".curriculum",
    "TerrainCurriculum": ".curriculum",
    "KineGenDirectEnv": ".env",
    "ManagerBasedTask": ".manager_task",
    "ManagerBasedTaskCfg": ".manager_task",
    "DirectSession": ".session",
    "CommandSource": ".task",
    "CurriculumBindableCommandSource": ".task",
    "DirectTask": ".task",
    "DirectTaskCfg": ".task",
    "EmptyCommandSource": ".task",
}


def __getattr__(name: str) -> Any:
    module_name = _LAZY_EXPORTS.get(name)
    if module_name is None:
        raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
    module = importlib.import_module(module_name, __name__)
    value = getattr(module, name)
    globals()[name] = value
    return value


def __dir__() -> list[str]:
    return sorted(__all__)


__all__ = [
    "CommandSource",
    "CurriculumBindableCommandSource",
    "CapabilityOperation",
    "CapabilityStatus",
    "DirectSession",
    "EmptyCommandSource",
    "ROBOT_ACTUATOR_TARGET_FIELD",
    "ObservationShapeTable",
    "ROBOT_CONTACT_OBSERVATION_FRAME",
    "ROBOT_JOINT_OBSERVATION_FRAME",
    "resolve_robot_actions",
    "robot_actuator_action_schema",
    "ROBOT_OBSERVATION_FRAME",
    "ROBOT_OBSERVATION_SOURCE",
    "robot_observation_schema",
    "validate_robot_shape_agreement",
    "DirectTask",
    "DirectTaskCfg",
    "ManagerBasedTask",
    "ManagerBasedTaskCfg",
    "TaskCapabilities",
    "TaskCapability",
    "TerminationEvaluator",
    "TerminationTerm",
    "combine_termination_terms",
    "CurriculumManager",
    "CurriculumStep",
    "CurriculumTerm",
    "TerrainCurriculum",
    "KineGenDirectEnv",
    "InitialState",
    "PhysicalCommandBatch",
    "PostResetState",
    "SessionSchema",
    "StateBatch",
    "StepContext",
    "TerminationResult",
    "TransitionState",
]
