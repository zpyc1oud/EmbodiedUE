"""Define the typed PhantomX walking task configuration and configspec loading."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from enum import StrEnum
from pathlib import Path

from ...assets.robots import get_robot_asset
from ...assets.robots.phantomx import PHANTOMX_ASSET_PATH, PHANTOMX_FEET, PHANTOMX_JOINTS
from ...core.config.configspec import MISSING, configspec, spec_field
from ...core.config.models import DirectTaskConfig
from ...core.config.paths import repository_config_root
from ...core.config.training_spec import (
    TaskTrainingConfig,
    TrainingDocumentHeaderCfg,
    build_worker_and_runner,
    load_terrain_yaml,
    load_yaml_mapping,
    parse_task_with_reward_section,
    parse_training_document,
    read_training_yaml_text,
)
from ...errors import ConfigError

PHANTOMX_TASK_ID = "UERL-PhantomX-Walk-v0"
PHANTOMX_TERRAIN_TASK_ID = "UERL-PhantomX-ContinuousTerrain-v0"
PHANTOMX_DISCRETE_TERRAIN_TASK_ID = "UERL-PhantomX-DiscreteTerrain-v0"
PHANTOMX_PURSUIT_TASK_ID = "UERL-PhantomX-Pursuit-v0"
PHANTOMX_TASK_VERSION = "2.0.0"
PHANTOMX_ENVIRONMENT_ID = "uerl.environment.shared_world"
PHANTOMX_SLOT_ISOLATED_ENVIRONMENT_ID = "uerl.environment.slot_isolated"
PHANTOMX_TERRAIN_ENVIRONMENT_ID = PHANTOMX_SLOT_ISOLATED_ENVIRONMENT_ID
PHANTOMX_DISCRETE_TERRAIN_ENVIRONMENT_ID = PHANTOMX_ENVIRONMENT_ID
PHANTOMX_PURSUIT_ENVIRONMENT_ID = "uerl.environment.authored_pursuit"
PHANTOMX_ROBOT_ID = "uerl.robot.skeletal_mesh"
PHANTOMX_TERRAIN_CONFIG_PATH = "phantomx/terrain_continuous.yaml"
PHANTOMX_DISCRETE_TERRAIN_CONFIG_PATH = "phantomx/terrain_discrete.yaml"
# The policy receives the completed control interval in milliseconds. Keeping
# the scale beside the task contract makes the training declaration and the
# exported deployment plan use the same unit conversion.
PHANTOMX_CONTROL_FRAME_DT_SCALE = 100.0

PHANTOMX_COMMAND_FIELDS = (
    "task.command.initial_linear_velocity",
    "task.command.heading",
    "task.command.post_turn_linear_velocity",
)

DEFAULT_PHANTOMX_TRAINING_CONFIG = repository_config_root() / "phantomx" / "flat.yaml"
DEFAULT_PHANTOMX_TERRAIN_CONFIG = repository_config_root() / "phantomx" / "terrain_continuous.yaml"
DEFAULT_PHANTOMX_DISCRETE_TERRAIN_CONFIG = repository_config_root() / "phantomx" / "terrain_discrete.yaml"

_PHANTOMX_REWARD_FIELD_MAP: Mapping[str, str] = {
    "track_lin_vel_xy": "track_lin_vel_xy_weight",
    "track_ang_vel_z": "track_ang_vel_z_weight",
    "lin_vel_z_l2": "lin_vel_z_l2_weight",
    "ang_vel_xy_l2": "ang_vel_xy_l2_weight",
    "flat_orientation_l2": "flat_orientation_l2_weight",
    "action_rate_l2": "action_rate_l2_weight",
    "dof_vel_l2": "dof_vel_l2_weight",
    "dof_acc_l2": "dof_acc_l2_weight",
    "gait_phase_contact": "gait_phase_contact_weight",
}
_PHANTOMX_RUNTIME_DEFAULTS: Mapping[str, object] = {
    "state_requirements": (),
    "action_schema": (),
    "parameters": {},
    "max_episode_steps": 0,
}


@configspec
class PhantomXCurriculumConfig:
    """Configure automatic promotion from straight walking to turning."""

    window_episodes: int = spec_field(default=512, gt=0, integral=True)
    minimum_episodes: int = spec_field(default=128, gt=0, integral=True)
    promotion_success_rate: float = spec_field(default=0.6, ge=0.0, le=1.0, finite=True)
    velocity_error_threshold: float = spec_field(default=0.20, gt=0.0, finite=True)


class PhantomXCommandSampling(StrEnum):
    STAGED = "staged"
    UNIFORM_VELOCITY = "uniform_velocity"


@configspec
class PhantomXCommandConfig:
    """Configure episode-boundary command sampling owned by Python."""

    sampling: PhantomXCommandSampling = spec_field(default=PhantomXCommandSampling.STAGED)
    lateral_speed_min: float = spec_field(default=0.0, finite=True)
    lateral_speed_max: float = spec_field(default=0.0, finite=True)
    initial_speed_min: float = spec_field(default=0.4, finite=True)
    initial_speed_max: float = spec_field(default=0.5, finite=True)
    post_turn_speed_min: float = spec_field(default=0.4, ge=0.0, finite=True)
    post_turn_speed_max: float = spec_field(default=0.5, finite=True)
    heading_delta_min: float = spec_field(default=-math.pi, finite=True)
    heading_delta_max: float = spec_field(default=math.pi, finite=True)
    resampling_time_min_s: float = spec_field(default=5.0, gt=0.0, finite=True)
    resampling_time_max_s: float = spec_field(default=10.0, gt=0.0, finite=True)
    standing_probability: float = spec_field(default=0.1, ge=0.0, le=1.0, finite=True)
    heading_command: bool = spec_field(default=True)
    yaw_rate_min: float = spec_field(default=-0.5, finite=True)
    yaw_rate_max: float = spec_field(default=0.5, finite=True)
    turn_in_place_probability: float = spec_field(default=0.0, ge=0.0, le=1.0, finite=True)


@configspec
class PhantomXObservationNoiseConfig:
    """Training-only Gaussian noise on actor proprioception. Not part of the plan."""

    lin_vel_b: float = spec_field(default=0.05, ge=0.0, finite=True)
    ang_vel_b: float = spec_field(default=0.1, ge=0.0, finite=True)
    gravity_b: float = spec_field(default=0.025, ge=0.0, finite=True)
    joint_pos_rel: float = spec_field(default=0.01, ge=0.0, finite=True)
    joint_vel: float = spec_field(default=0.05, ge=0.0, finite=True)


@configspec
class PhantomXTrainingEventConfig:
    """Domain randomization applied by training, not by play or evaluation."""

    static_friction_min: float = spec_field(default=0.7, ge=0.0, finite=True)
    static_friction_max: float = spec_field(default=1.1, ge=0.0, finite=True)
    dynamic_friction_min: float = spec_field(default=0.5, ge=0.0, finite=True)
    dynamic_friction_max: float = spec_field(default=0.9, ge=0.0, finite=True)
    push_velocity_min_mps: float = spec_field(default=-0.2, finite=True)
    push_velocity_max_mps: float = spec_field(default=0.2, finite=True)
    push_interval_min_s: float = spec_field(default=1.0, gt=0.0, finite=True)
    push_interval_max_s: float = spec_field(default=1.5, gt=0.0, finite=True)


@configspec
class PhantomXRewardCfg:
    """Signed Isaac Lab velocity-tracking reward weights under ``task.reward``."""

    track_lin_vel_xy: float = spec_field(default=MISSING, finite=True)
    track_ang_vel_z: float = spec_field(default=MISSING, finite=True)
    lin_vel_z_l2: float = spec_field(default=MISSING, finite=True)
    ang_vel_xy_l2: float = spec_field(default=MISSING, finite=True)
    flat_orientation_l2: float = spec_field(default=MISSING, finite=True)
    action_rate_l2: float = spec_field(default=MISSING, finite=True)
    dof_vel_l2: float = spec_field(default=MISSING, finite=True)
    dof_acc_l2: float = spec_field(default=MISSING, finite=True)
    gait_phase_contact: float = spec_field(default=MISSING, finite=True)


@configspec
class PhantomXTaskConfig(DirectTaskConfig):
    """Single source of truth for PhantomX walking reward, termination, and action settings."""

    state_requirements: tuple[str, ...] = ()
    action_schema: tuple[str, ...] = ()
    max_episode_steps: int = 0
    max_episode_duration_s: float | None = spec_field(default=20.0, gt=0.0, finite=True)
    reference_dt_s: float | None = spec_field(default=0.02, gt=0.0, finite=True)
    slot_fault_reward: float = spec_field(default=-10.0, finite=True)
    action_clip: float = spec_field(default=1.0, gt=0.0, finite=True)
    velocity_tracking_std: float = spec_field(default=0.25, gt=0.0, finite=True)
    yaw_rate_tracking_std: float = spec_field(default=0.5, gt=0.0, finite=True)
    gait_frequency_hz: float = spec_field(default=2.0, gt=0.0, finite=True)
    track_lin_vel_xy_weight: float = spec_field(default=1.5, finite=True)
    track_ang_vel_z_weight: float = spec_field(default=0.75, finite=True)
    lin_vel_z_l2_weight: float = spec_field(default=-2.0, finite=True)
    ang_vel_xy_l2_weight: float = spec_field(default=-0.05, finite=True)
    flat_orientation_l2_weight: float = spec_field(default=-2.5, finite=True)
    action_rate_l2_weight: float = spec_field(default=-0.01, finite=True)
    dof_vel_l2_weight: float = spec_field(default=-0.0005, finite=True)
    dof_acc_l2_weight: float = spec_field(default=-2.5e-7, finite=True)
    gait_phase_contact_weight: float = spec_field(default=1.0, finite=True)
    heading_control_stiffness: float = spec_field(default=0.5, gt=0.0, finite=True)
    max_yaw_rate: float = spec_field(default=1.0, gt=0.0, finite=True)
    turn_start_distance: float = spec_field(default=0.5, gt=0.0, finite=True)
    turn_completion_tolerance: float = spec_field(default=0.1, gt=0.0, finite=True)
    command: PhantomXCommandConfig = spec_field(default_factory=PhantomXCommandConfig, require_all=True)
    curriculum: PhantomXCurriculumConfig = spec_field(default_factory=PhantomXCurriculumConfig, require_all=True)
    base_contact_force_threshold: float = spec_field(default=1.0, gt=0.0, finite=True)
    observation_noise: PhantomXObservationNoiseConfig = spec_field(
        default_factory=PhantomXObservationNoiseConfig, require_all=True
    )
    events: PhantomXTrainingEventConfig = spec_field(default_factory=PhantomXTrainingEventConfig, require_all=True)

    @classmethod
    def from_direct(cls, config: DirectTaskConfig) -> PhantomXTaskConfig:
        if isinstance(config, cls):
            return config
        return cls(
            parameters=config.parameters,
            max_episode_steps=config.max_episode_steps,
            max_episode_duration_s=(
                config.max_episode_duration_s
                if config.max_episode_duration_s is not None
                else config.max_episode_steps * 0.02
                if config.max_episode_steps > 0
                else None
            ),
            reference_dt_s=config.reference_dt_s or 0.02,
            slot_fault_reward=config.slot_fault_reward,
        )


@dataclass(frozen=True, slots=True)
class PhantomXTrainingConfig(TaskTrainingConfig[PhantomXTaskConfig]):
    """Hold the asset-library PhantomX Robot and YAML task partitions."""


PhantomXTrainingCfg = PhantomXTrainingConfig


def load_phantomx_training_config(path: Path | None = None) -> PhantomXTrainingConfig:
    """Load training YAML through configspec and assemble runtime partitions."""

    config_path = DEFAULT_PHANTOMX_TRAINING_CONFIG if path is None else path
    text = read_training_yaml_text(config_path, label="PhantomX training config")
    return parse_phantomx_training_config(text, source=str(config_path))


def load_phantomx_terrain_config(path: Path | None = None) -> Mapping[str, object]:
    """Load the continuous heightfield profile owned by its terrain Task."""

    return load_terrain_yaml(
        DEFAULT_PHANTOMX_TERRAIN_CONFIG if path is None else path,
        label="PhantomX terrain config",
    )


def load_phantomx_discrete_terrain_config(path: Path | None = None) -> Mapping[str, object]:
    """Load the discrete curriculum profile owned by its terrain Task."""

    return load_terrain_yaml(
        DEFAULT_PHANTOMX_DISCRETE_TERRAIN_CONFIG if path is None else path,
        label="PhantomX terrain config",
    )


def parse_phantomx_training_config(text: str, *, source: str = "<string>") -> PhantomXTrainingConfig:
    """Parse PhantomX training YAML with ``from_mapping`` validation."""

    document = load_yaml_mapping(text, source=source, label="PhantomX training config")
    header, task = parse_training_document(
        document,
        parse_task=lambda raw: parse_task_with_reward_section(
            raw,
            task_cls=PhantomXTaskConfig,
            reward_cls=PhantomXRewardCfg,
            reward_field_map=_PHANTOMX_REWARD_FIELD_MAP,
            runtime_defaults=_PHANTOMX_RUNTIME_DEFAULTS,
            non_null_fields=("max_episode_duration_s", "reference_dt_s"),
        ),
    )
    return _assemble_phantomx_training_config(header, task)


def _assemble_phantomx_training_config(
    header: TrainingDocumentHeaderCfg,
    task: PhantomXTaskConfig,
) -> PhantomXTrainingConfig:
    """Apply PhantomX invariants and build runtime Worker/Task/runner objects."""

    _validate_phantomx_invariants(task)
    if header.robot.asset_path != PHANTOMX_ASSET_PATH:
        raise ConfigError(
            f"robot.asset_path must equal {PHANTOMX_ASSET_PATH!r}",
            code="CONFIG_OUT_OF_RANGE",
            path="robot.asset_path",
        )
    robot_asset = get_robot_asset(header.robot.asset)
    if header.robot.asset_path != robot_asset.asset_path:
        raise ConfigError(
            f"robot.asset_path must equal {robot_asset.asset_path!r} for {header.robot.asset!r}",
            code="CONFIG_OUT_OF_RANGE",
            path="robot.asset_path",
        )
    robot_config = robot_asset.to_robot_config()
    environment_config = header.worker.layout.to_environment_config()
    worker, runner = build_worker_and_runner(
        header=header,
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        robot_config=robot_config,
        environment_config=environment_config,
    )
    return PhantomXTrainingConfig(
        header.robot.asset_path,
        Path(header.robot.asset),
        robot_config,
        task,
        worker,
        runner,
    )


def _validate_phantomx_invariants(task: PhantomXTaskConfig) -> None:
    """Enforce command/curriculum cross-field rules after configspec parse."""

    command = task.command
    if command.sampling is PhantomXCommandSampling.STAGED and command.initial_speed_min < 0.0:
        raise ConfigError(
            "Staged speed must be non-negative",
            code="CONFIG_OUT_OF_RANGE",
            path="task.command.initial_speed_min",
        )
    if (
        command.lateral_speed_min > command.lateral_speed_max
        or (command.sampling is PhantomXCommandSampling.UNIFORM_VELOCITY and command.turn_in_place_probability > 0.0)
        or (
            command.sampling is PhantomXCommandSampling.STAGED
            and (command.lateral_speed_min != 0.0 or command.lateral_speed_max != 0.0)
        )
        or command.yaw_rate_min > command.yaw_rate_max
        or command.standing_probability + command.turn_in_place_probability > 1.0
        or (command.heading_command and command.turn_in_place_probability > 0.0)
        or command.initial_speed_min > command.initial_speed_max
        or command.post_turn_speed_min > command.post_turn_speed_max
        or command.heading_delta_min > command.heading_delta_max
        or command.resampling_time_min_s > command.resampling_time_max_s
    ):
        raise ConfigError(
            "PhantomX command ranges are invalid",
            code="CONFIG_OUT_OF_RANGE",
            path="task.command",
        )
    events = task.events
    if (
        events.static_friction_min > events.static_friction_max
        or events.dynamic_friction_min > events.dynamic_friction_max
        or events.push_velocity_min_mps > events.push_velocity_max_mps
        or events.push_interval_min_s > events.push_interval_max_s
    ):
        raise ConfigError(
            "PhantomX training event ranges are invalid",
            code="CONFIG_OUT_OF_RANGE",
            path="task.events",
        )
    curriculum = task.curriculum
    if curriculum.minimum_episodes > curriculum.window_episodes:
        raise ConfigError(
            "minimum_episodes must not exceed window_episodes",
            code="CONFIG_OUT_OF_RANGE",
            path="task.curriculum.minimum_episodes",
        )


__all__ = [
    "DEFAULT_PHANTOMX_DISCRETE_TERRAIN_CONFIG",
    "DEFAULT_PHANTOMX_TERRAIN_CONFIG",
    "DEFAULT_PHANTOMX_TRAINING_CONFIG",
    "PHANTOMX_ASSET_PATH",
    "PHANTOMX_COMMAND_FIELDS",
    "PHANTOMX_DISCRETE_TERRAIN_ENVIRONMENT_ID",
    "PHANTOMX_DISCRETE_TERRAIN_TASK_ID",
    "PHANTOMX_ENVIRONMENT_ID",
    "PHANTOMX_FEET",
    "PHANTOMX_JOINTS",
    "PHANTOMX_ROBOT_ID",
    "PHANTOMX_SLOT_ISOLATED_ENVIRONMENT_ID",
    "PHANTOMX_TASK_ID",
    "PHANTOMX_TASK_VERSION",
    "PHANTOMX_TERRAIN_ENVIRONMENT_ID",
    "PHANTOMX_TERRAIN_TASK_ID",
    "PhantomXCommandConfig",
    "PhantomXCommandSampling",
    "PhantomXCurriculumConfig",
    "PhantomXObservationNoiseConfig",
    "PhantomXTaskConfig",
    "PhantomXTrainingCfg",
    "PhantomXTrainingConfig",
    "PhantomXTrainingEventConfig",
    "load_phantomx_discrete_terrain_config",
    "load_phantomx_terrain_config",
    "load_phantomx_training_config",
    "parse_phantomx_training_config",
]
