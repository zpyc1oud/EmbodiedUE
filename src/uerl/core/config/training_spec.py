"""Shared training YAML configspec partitions and loaders reused by tasks."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Generic, Literal, TypeVar

import yaml

from ...errors import ConfigError
from .configspec import MISSING, configspec, from_mapping, spec_field, to_dict
from .models import DirectTaskConfig, RslRlRunnerConfig, WorkerConfig, validate_decimation_int32_range
from .robot import RobotConfig, RobotSpec, RobotTopology, merge_robot_spec
from .terrain_spec import parse_terrain_config
from .yaml_loader import load_unique_yaml

TaskConfigT = TypeVar("TaskConfigT", bound=DirectTaskConfig)
RewardCfgT = TypeVar("RewardCfgT")


@dataclass(frozen=True, slots=True)
class TaskTrainingConfig(Generic[TaskConfigT]):
    """Hold resolved Robot semantics, task config, worker config, and runner partitions."""

    robot_asset_path: str
    robot_config_path: Path
    robot_config: RobotConfig
    task: TaskConfigT
    worker: WorkerConfig
    runner: RslRlRunnerConfig

    def resolve_robot_spec(self, topology: Mapping[str, object]) -> RobotSpec:
        """Bind the configured Robot semantics to one UE topology response."""

        return merge_robot_spec(self.robot_config, RobotTopology.from_response(topology))


@configspec
class RobotRefCfg:
    """UE asset path plus built-in Python Robot asset declaration key."""

    asset: str = spec_field(default=MISSING, min_length=1)
    asset_path: str = spec_field(default=MISSING, min_length=1)


@configspec
class SharedWorldLayoutCfg:
    """Shared-world Slot grid layout scalars."""

    spacing_x_m: float = spec_field(default=MISSING, gt=0.0, finite=True)
    spacing_y_m: float = spec_field(default=MISSING, gt=0.0, finite=True)
    columns: float = spec_field(default=MISSING, ge=1.0, le=65536.0, finite=True)
    origin_x_m: float = spec_field(default=MISSING, finite=True)
    origin_y_m: float = spec_field(default=MISSING, finite=True)
    trace_start_z_m: float = spec_field(default=10.0, finite=True)
    trace_depth_m: float = spec_field(default=20.0, gt=0.0, finite=True)

    def to_environment_config(self) -> dict[str, float]:
        """Project validated layout scalars into UE environment scalar keys."""

        if not float(self.columns).is_integer():
            raise ConfigError(
                "layout.columns must be an integer count",
                code="CONFIG_OUT_OF_RANGE",
                path="worker.layout.columns",
            )
        return {
            "environment.spacing_x_m": float(self.spacing_x_m),
            "environment.spacing_y_m": float(self.spacing_y_m),
            "environment.columns": float(self.columns),
            "environment.origin_x_m": float(self.origin_x_m),
            "environment.origin_y_m": float(self.origin_y_m),
            "environment.trace_start_z_m": float(self.trace_start_z_m),
            "environment.trace_depth_m": float(self.trace_depth_m),
        }


@configspec
class SharedWorldWorkerCfg:
    """YAML worker partition projected into ``WorkerConfig`` for shared worlds."""

    slot_count: int = spec_field(default=MISSING, gt=0, le=65536, integral=True)
    physics_dt: float = spec_field(default=MISSING, gt=0.0, le=1.0, finite=True)
    decimation: tuple[int, int] = spec_field(default=MISSING, item_gt=0, ordered=True)
    layout: SharedWorldLayoutCfg = MISSING
    run_seed: int = spec_field(default=0, ge=0, le=2**64 - 1, integral=True)


@configspec
class RslRlObsGroupsCfg:
    """Actor/critic observation group names for RSL-RL."""

    actor: tuple[str, ...] = spec_field(default=MISSING, min_length=1)
    critic: tuple[str, ...] = spec_field(default=MISSING, min_length=1)


@configspec
class RslRlRunnerParametersCfg:
    """Strict runner.parameters partition shared by training YAML loaders."""

    experiment_name: str = spec_field(default=MISSING, min_length=1)
    run_name: str = spec_field(default=MISSING, min_length=1)
    hidden_dims: tuple[int, ...] = spec_field(default=MISSING, min_length=1, item_gt=0)
    activation: str = spec_field(default=MISSING, min_length=1)
    learning_rate: float = spec_field(default=MISSING, gt=0.0, finite=True)
    gamma: float = spec_field(default=MISSING, ge=0.0, le=1.0, finite=True)
    lam: float = spec_field(default=MISSING, ge=0.0, le=1.0, finite=True)
    init_std: float = spec_field(default=MISSING, gt=0.0, finite=True)
    save_interval: int = spec_field(default=50, gt=0, integral=True)
    num_learning_epochs: int = spec_field(default=5, gt=0, integral=True)
    num_mini_batches: int = spec_field(default=4, gt=0, integral=True)
    clip_param: float = spec_field(default=0.2, gt=0.0, finite=True)
    entropy_coef: float = spec_field(default=0.001, finite=True)
    desired_kl: float = spec_field(default=0.01, gt=0.0, finite=True)
    obs_normalization: bool = True
    obs_groups: RslRlObsGroupsCfg = spec_field(
        default_factory=lambda: RslRlObsGroupsCfg(actor=("policy",), critic=("critic",))
    )
    actor_class_name: str = spec_field(default="rsl_rl.models.mlp_model:MLPModel", min_length=1)
    critic_class_name: str = spec_field(default="rsl_rl.models.mlp_model:MLPModel", min_length=1)
    algorithm_class_name: str = spec_field(default="rsl_rl.algorithms.ppo:PPO", min_length=1)
    check_for_nan: bool = True
    rnd_cfg: Literal[None] = None
    symmetry_cfg: Literal[None] = None


@configspec
class RslRlRunnerCfg:
    """YAML runner partition assembled into ``RslRlRunnerConfig``."""

    rollout_length: int = spec_field(default=MISSING, gt=0, integral=True)
    max_iterations: int = spec_field(default=MISSING, gt=0, integral=True)
    device: str = spec_field(default=MISSING, min_length=1)
    parameters: RslRlRunnerParametersCfg = MISSING


@configspec
class TrainingDocumentHeaderCfg:
    """Shared top-level training YAML envelope outside the task-specific section."""

    robot: RobotRefCfg = MISSING
    worker: SharedWorldWorkerCfg = MISSING
    runner: RslRlRunnerCfg = MISSING


def validate_obs_group_names(groups: RslRlObsGroupsCfg) -> None:
    """Reject blank observation group names that configspec cannot yet constrain."""

    for group_name, values in (("actor", groups.actor), ("critic", groups.critic)):
        for index, item in enumerate(values):
            if not item:
                raise ConfigError(
                    "observation groups must be non-empty string lists",
                    code="CONFIG_OUT_OF_RANGE",
                    path=f"runner.parameters.obs_groups.{group_name}[{index}]",
                )


def read_training_yaml_text(path: Path, *, label: str) -> str:
    """Read a training YAML file or raise ``CONFIG_NOT_FOUND``."""

    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise ConfigError(
            f"{label} not found at {path}",
            code="CONFIG_NOT_FOUND",
            path=str(path),
        ) from exc


def load_yaml_mapping(text: str, *, source: str, label: str) -> dict[str, object]:
    """Parse YAML text and require a top-level mapping with unique keys."""

    try:
        document = load_unique_yaml(text)
    except yaml.YAMLError as exc:
        raise ConfigError(
            f"{label} is not valid YAML",
            code="CONFIG_INVALID_YAML",
            path=source,
        ) from exc
    if not isinstance(document, Mapping):
        raise ConfigError(
            "expected a mapping with string keys",
            code="CONFIG_NOT_MAPPING",
            path=source,
        )
    return dict(document)


def _require_section_mapping(value: object, *, path: str) -> Mapping[str, Any]:
    if not isinstance(value, Mapping):
        raise ConfigError(f"expected a mapping for {path!r}", code="CONFIG_NOT_MAPPING", path=path)
    return value


def parse_training_document(
    document: Mapping[str, object],
    *,
    parse_task: Callable[[object], TaskConfigT],
) -> tuple[TrainingDocumentHeaderCfg, TaskConfigT]:
    """Validate the four standard top-level training YAML keys and parse each partition."""

    allowed_keys = {"robot", "task", "worker", "runner"}
    for key in document:
        if key not in allowed_keys:
            raise ConfigError(
                f"unknown configuration key {key!r}",
                code="CONFIG_UNKNOWN_KEY",
                path=key,
            )
    for required_key in ("robot", "task", "worker", "runner"):
        if required_key not in document:
            raise ConfigError(
                f"missing required configuration key {required_key!r}",
                code="CONFIG_MISSING_FIELD",
                path=required_key,
            )
    robot = from_mapping(RobotRefCfg, _require_section_mapping(document["robot"], path="robot"), path="robot")
    task = parse_task(document["task"])
    worker = from_mapping(
        SharedWorldWorkerCfg, _require_section_mapping(document["worker"], path="worker"), path="worker"
    )
    runner = from_mapping(RslRlRunnerCfg, _require_section_mapping(document["runner"], path="runner"), path="runner")
    return TrainingDocumentHeaderCfg(robot=robot, worker=worker, runner=runner), task


def parse_task_with_reward_section(
    raw_task: object,
    *,
    task_cls: type[TaskConfigT],
    reward_cls: type[RewardCfgT],
    reward_field_map: Mapping[str, str],
    runtime_defaults: Mapping[str, object],
    non_null_fields: tuple[str, ...] = (),
) -> TaskConfigT:
    """Parse a YAML ``task`` mapping with a nested ``reward`` block directly into ``task_cls``."""

    if not isinstance(raw_task, Mapping):
        raise ConfigError("expected a mapping for 'task'", code="CONFIG_NOT_MAPPING", path="task")
    forbidden = set(runtime_defaults) | set(reward_field_map.values())
    for key in raw_task:
        if key in forbidden:
            raise ConfigError(f"unknown configuration key {key!r}", code="CONFIG_UNKNOWN_KEY", path=f"task.{key}")
    if "reward" not in raw_task:
        raise ConfigError(
            "missing required configuration key 'reward'", code="CONFIG_MISSING_FIELD", path="task.reward"
        )
    reward_cfg = from_mapping(reward_cls, raw_task["reward"], path="task.reward")
    reward_dict = to_dict(reward_cfg)
    for field_name in non_null_fields:
        if field_name in raw_task and raw_task[field_name] is None:
            raise ConfigError(
                f"expected a number for 'task.{field_name}'",
                code="CONFIG_TYPE_MISMATCH",
                path=f"task.{field_name}",
            )
    merged: dict[str, Any] = {key: value for key, value in raw_task.items() if key != "reward"}
    for yaml_key, target_field in reward_field_map.items():
        merged[target_field] = reward_dict[yaml_key]
    merged.update(runtime_defaults)
    return from_mapping(task_cls, merged, path="task", require_all=True)


def build_worker_and_runner(
    *,
    header: TrainingDocumentHeaderCfg,
    environment_id: str,
    robot_id: str,
    robot_config: RobotConfig,
    environment_config: Mapping[str, object],
    terrain_config: Mapping[str, object] | None = None,
    terrain_config_path: Path | None = None,
) -> tuple[WorkerConfig, RslRlRunnerConfig]:
    """Validate shared runner/worker invariants and construct runtime config partitions."""

    validate_obs_group_names(header.runner.parameters.obs_groups)
    validate_decimation_int32_range(header.worker.decimation)
    worker = WorkerConfig(
        slot_count=header.worker.slot_count,
        physics_dt=header.worker.physics_dt,
        decimation=header.worker.decimation,
        environment_id=environment_id,
        robot_id=robot_id,
        environment_config=dict(environment_config),
        robot_asset_path=header.robot.asset_path,
        robot_config_path=Path(header.robot.asset),
        robot_semantics=robot_config,
        robot_config={},
        run_seed=header.worker.run_seed,
        terrain_config={} if terrain_config is None else dict(terrain_config),
        terrain_config_path=terrain_config_path,
    )
    runner = RslRlRunnerConfig(
        rollout_length=header.runner.rollout_length,
        max_iterations=header.runner.max_iterations,
        device=header.runner.device,
        parameters=to_dict(header.runner.parameters),
    )
    return worker, runner


def load_terrain_yaml(path: Path, *, label: str) -> dict[str, object]:
    """Load and validate a Python-owned terrain profile YAML file."""

    text = read_training_yaml_text(path, label=label)
    document = load_yaml_mapping(text, source=str(path), label=label)
    return parse_terrain_config(document)


__all__ = [
    "RobotRefCfg",
    "RslRlObsGroupsCfg",
    "RslRlRunnerCfg",
    "RslRlRunnerParametersCfg",
    "SharedWorldLayoutCfg",
    "SharedWorldWorkerCfg",
    "TaskTrainingConfig",
    "TrainingDocumentHeaderCfg",
    "build_worker_and_runner",
    "load_terrain_yaml",
    "load_yaml_mapping",
    "parse_task_with_reward_section",
    "parse_training_document",
    "read_training_yaml_text",
    "validate_obs_group_names",
]
