"""Expose task-neutral training assembly entry points."""

from typing import TYPE_CHECKING, Any

from ..application.run_config import build_run_config
from ..core.config.options import parse_config_options
from ..host.launch import DEFAULT_TRAINING_MAP, WORKER_LOCKSTEP_PHYSICS_ARGS, build_launch_overrides
from .export import export_policy, export_policy_offline, robot_runtime_from_config
from .runs import (
    RunSummary,
    list_runs,
    make_run_directory,
    record_command,
    resolve_resume_checkpoint,
    resolve_run_directory,
)

__all__ = [
    "DEFAULT_TRAINING_MAP",
    "TrainingResult",
    "WORKER_LOCKSTEP_PHYSICS_ARGS",
    "build_launch_overrides",
    "build_rsl_rl_train_config",
    "build_run_config",
    "export_policy",
    "export_policy_offline",
    "robot_runtime_from_config",
    "parse_config_options",
    "run_evaluation",
    "run_training",
    "RunSummary",
    "list_runs",
    "make_run_directory",
    "record_command",
    "resolve_resume_checkpoint",
    "resolve_run_directory",
]


if TYPE_CHECKING:
    from .rsl_rl.config import build_rsl_rl_train_config
    from .runner import TrainingResult, run_evaluation, run_training


def __getattr__(name: str) -> Any:
    """Load the learning runtime only for callers that request its entry points."""
    if name == "build_rsl_rl_train_config":
        from .rsl_rl.config import build_rsl_rl_train_config

        return build_rsl_rl_train_config
    if name in {"TrainingResult", "run_evaluation", "run_training"}:
        from . import runner

        value = getattr(runner, name)
        globals()[name] = value
        return value
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
