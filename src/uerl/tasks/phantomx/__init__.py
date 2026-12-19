"""Expose the PhantomX walking task and registration helpers."""

from .config import (
    PHANTOMX_COMMAND_FIELDS,
    PHANTOMX_ENVIRONMENT_ID,
    PHANTOMX_FEET,
    PHANTOMX_ROBOT_ID,
    PHANTOMX_TASK_ID,
    PHANTOMX_TASK_VERSION,
    PhantomXCommandConfig,
    PhantomXCurriculumConfig,
    PhantomXTaskConfig,
    PhantomXTrainingConfig,
    load_phantomx_training_config,
    parse_phantomx_training_config,
)
from .curriculum import PhantomXCommandCurriculum
from .registration import (
    create_phantomx_registration,
    create_phantomx_runner_config,
    create_phantomx_task,
    create_phantomx_task_config,
    create_phantomx_worker_config,
    register_phantomx,
)
from .rough import PHANTOMX_ROUGH_TASK_ID
from .task import PhantomXTask

__all__ = [
    "PHANTOMX_COMMAND_FIELDS",
    "PHANTOMX_FEET",
    "PHANTOMX_ENVIRONMENT_ID",
    "PHANTOMX_ROBOT_ID",
    "PHANTOMX_ROUGH_TASK_ID",
    "PHANTOMX_TASK_ID",
    "PHANTOMX_TASK_VERSION",
    "PhantomXCommandConfig",
    "PhantomXCommandCurriculum",
    "PhantomXCurriculumConfig",
    "PhantomXTask",
    "PhantomXTaskConfig",
    "PhantomXTrainingConfig",
    "create_phantomx_registration",
    "create_phantomx_runner_config",
    "create_phantomx_task",
    "create_phantomx_task_config",
    "create_phantomx_worker_config",
    "load_phantomx_training_config",
    "parse_phantomx_training_config",
    "register_phantomx",
]
