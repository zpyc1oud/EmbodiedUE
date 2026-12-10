"""Define the typed Cart-Pole task parameters and YAML configspec loading."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from math import ceil
from pathlib import Path
from typing import cast

from ...assets.robots import get_robot_asset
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

CARTPOLE_TASK_ID = "UERL-CartPole-Direct-v0"
CARTPOLE_TASK_VERSION = "1.0.0"
CARTPOLE_ENVIRONMENT_ID = "uerl.environment.shared_world"
CARTPOLE_ROBOT_ID = "uerl.robot.skeletal_mesh"
CARTPOLE_PHYSICS_DT = 1.0 / 120.0
CARTPOLE_DECIMATION = 2
CARTPOLE_CONTROL_DT = CARTPOLE_PHYSICS_DT * CARTPOLE_DECIMATION
CARTPOLE_MAX_EPISODE_STEPS = 300
CARTPOLE_TERRAIN_CONFIG_PATH = "cartpole/terrain_flat.yaml"
DEFAULT_CARTPOLE_TERRAIN_CONFIG = repository_config_root() / "cartpole" / "terrain_flat.yaml"
DEFAULT_CARTPOLE_TRAINING_CONFIG = repository_config_root() / "cartpole" / "flat.yaml"

_CARTPOLE_REWARD_FIELD_MAP: Mapping[str, str] = {
    "alive": "rew_scale_alive",
    "terminated": "rew_scale_terminated",
    "pole_position": "rew_scale_pole_pos",
    "cart_velocity": "rew_scale_cart_vel",
    "pole_velocity": "rew_scale_pole_vel",
}
_CARTPOLE_RUNTIME_DEFAULTS: Mapping[str, object] = {
    "state_requirements": (),
    "action_schema": (),
    "parameters": {},
    "max_episode_duration_s": None,
    "reference_dt_s": None,
}


@configspec
class CartPoleRewardCfg:
    """Reward scale partition under ``task.reward``."""

    alive: float = spec_field(default=MISSING, finite=True)
    terminated: float = spec_field(default=MISSING, finite=True)
    pole_position: float = spec_field(default=MISSING, finite=True)
    cart_velocity: float = spec_field(default=MISSING, finite=True)
    pole_velocity: float = spec_field(default=MISSING, finite=True)


@configspec
class CartPoleTaskConfig(DirectTaskConfig):
    """Single source of truth for Cart-Pole action, termination, timeout, and reward settings."""

    state_requirements: tuple[str, ...] = ()
    action_schema: tuple[str, ...] = ()
    max_episode_steps: int = spec_field(default=CARTPOLE_MAX_EPISODE_STEPS, gt=0, integral=True)
    slot_fault_reward: float = spec_field(default=-2.0, finite=True)
    max_cart_position: float = spec_field(default=3.0, gt=0.0, finite=True)
    pole_angle_limit: float = spec_field(default=math.pi / 2, gt=0.0, finite=True)
    action_clip: float = spec_field(default=1.0, gt=0.0, finite=True)
    rew_scale_alive: float = spec_field(default=1.0, finite=True)
    rew_scale_terminated: float = spec_field(default=-2.0, finite=True)
    rew_scale_pole_pos: float = spec_field(default=-1.0, finite=True)
    rew_scale_cart_vel: float = spec_field(default=-0.01, finite=True)
    rew_scale_pole_vel: float = spec_field(default=-0.005, finite=True)

    @classmethod
    def from_direct(cls, config: DirectTaskConfig) -> CartPoleTaskConfig:
        """Convert a generic DirectTask Config to Cart-Pole defaults."""

        if isinstance(config, cls):
            return config
        return cls(
            parameters=config.parameters,
            max_episode_steps=config.max_episode_steps,
            slot_fault_reward=config.slot_fault_reward,
        )


@dataclass(frozen=True, slots=True)
class CartPoleTrainingConfig(TaskTrainingConfig[CartPoleTaskConfig]):
    """Hold the asset-library Cart-Pole Robot and YAML task partitions."""


CartPoleTaskCfg = CartPoleTaskConfig
CartPoleTrainingCfg = CartPoleTrainingConfig


def load_cartpole_training_config(path: Path | None = None) -> CartPoleTrainingConfig:
    """Load training YAML through configspec and assemble runtime partitions."""

    config_path = DEFAULT_CARTPOLE_TRAINING_CONFIG if path is None else path
    text = read_training_yaml_text(config_path, label="Cart-Pole training config")
    return parse_cartpole_training_config(text, source=str(config_path))


def parse_cartpole_training_config(
    text: str,
    *,
    source: str = "<string>",
) -> CartPoleTrainingConfig:
    """Parse Cart-Pole training YAML with ``from_mapping`` validation."""

    document = load_yaml_mapping(text, source=source, label="Cart-Pole training config")
    header, task = parse_training_document(
        document,
        parse_task=lambda raw: parse_task_with_reward_section(
            raw,
            task_cls=CartPoleTaskConfig,
            reward_cls=CartPoleRewardCfg,
            reward_field_map=_CARTPOLE_REWARD_FIELD_MAP,
            runtime_defaults=_CARTPOLE_RUNTIME_DEFAULTS,
        ),
    )
    return _assemble_cartpole_training_config(header, task)


def load_cartpole_terrain_config(path: Path | None = None) -> Mapping[str, object]:
    """Load the flat shared-world plane under CartPole slots."""

    return load_terrain_yaml(
        DEFAULT_CARTPOLE_TERRAIN_CONFIG if path is None else path,
        label="Cart-Pole terrain config",
    )


def _assemble_cartpole_training_config(
    header: TrainingDocumentHeaderCfg,
    task: CartPoleTaskConfig,
) -> CartPoleTrainingConfig:
    """Apply Cart-Pole invariants and build runtime Worker/Task/runner objects."""

    _validate_cartpole_invariants(header, task)
    if not header.robot.asset_path.startswith("/Game/"):
        raise ConfigError(
            "robot.asset_path must be a UE object path under /Game/",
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
    if len(robot_config.actuators) != 1:
        raise ConfigError(
            "Cart-Pole requires exactly one Robot actuator",
            code="CONFIG_OUT_OF_RANGE",
            path="robot.actuators",
        )

    terrain_config = load_cartpole_terrain_config()
    environment_config = _shared_world_layout(
        slot_count=header.worker.slot_count,
        columns=int(header.worker.layout.columns),
        terrain_config=terrain_config,
        trace_start_z_m=header.worker.layout.trace_start_z_m,
        trace_depth_m=header.worker.layout.trace_depth_m,
    )
    worker, runner = build_worker_and_runner(
        header=header,
        environment_id=CARTPOLE_ENVIRONMENT_ID,
        robot_id=CARTPOLE_ROBOT_ID,
        robot_config=robot_config,
        environment_config=environment_config,
        terrain_config=terrain_config,
        terrain_config_path=Path(CARTPOLE_TERRAIN_CONFIG_PATH),
    )
    return CartPoleTrainingConfig(
        robot_asset_path=header.robot.asset_path,
        robot_config_path=Path(header.robot.asset),
        robot_config=robot_config,
        task=task,
        worker=worker,
        runner=runner,
    )


def _shared_world_layout(
    *,
    slot_count: int,
    columns: int,
    terrain_config: Mapping[str, object],
    trace_start_z_m: float,
    trace_depth_m: float,
) -> dict[str, object]:
    """Centre a slot lattice on the generated plane patch."""

    if columns < 2:
        raise ConfigError(
            "shared_world columns must be at least 2 for a spawn lattice",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.layout.columns",
        )
    rows = ceil(slot_count / columns)
    if rows < 2:
        raise ConfigError(
            "shared_world needs at least two rows for the configured slot_count",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.slot_count",
        )
    cell_size = cast(tuple[float, float] | list[float], terrain_config["cell_size"])
    if not isinstance(cell_size, (list, tuple)) or len(cell_size) != 2:
        raise ConfigError(
            "terrain cell_size must be a length-2 sequence",
            code="CONFIG_TYPE_MISMATCH",
            path="terrain.cell_size",
        )
    border_width = float(cast(float, terrain_config["border_width"]))
    slot_margin = 0.5
    usable_x = float(cell_size[0]) - 2.0 * border_width - 2.0 * slot_margin
    usable_y = float(cell_size[1]) - 2.0 * border_width - 2.0 * slot_margin
    if usable_x <= 0.0 or usable_y <= 0.0:
        raise ConfigError(
            "Cart-Pole plane cell_size is too small for the spawn lattice",
            code="CONFIG_OUT_OF_RANGE",
            path="terrain.cell_size",
        )
    return {
        "environment.spacing_x_m": usable_x / float(columns - 1),
        "environment.spacing_y_m": usable_y / float(rows - 1),
        "environment.columns": float(columns),
        "environment.origin_x_m": -0.5 * usable_x,
        "environment.origin_y_m": -0.5 * usable_y,
        "environment.trace_start_z_m": float(trace_start_z_m),
        "environment.trace_depth_m": float(trace_depth_m),
    }


def _validate_cartpole_invariants(header: TrainingDocumentHeaderCfg, task: CartPoleTaskConfig) -> None:
    """Enforce Cart-Pole fixed step baseline and shared-world columns integrity."""

    if task.max_episode_steps != CARTPOLE_MAX_EPISODE_STEPS:
        raise ConfigError(
            "Cart-Pole requires a five-second episode at 60 Hz",
            code="CONFIG_OUT_OF_RANGE",
            path="task.max_episode_steps",
        )
    if not math.isclose(header.worker.physics_dt, CARTPOLE_PHYSICS_DT, rel_tol=0.0, abs_tol=1.0e-12):
        raise ConfigError(
            "Cart-Pole requires physics_dt = 1/120",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.physics_dt",
        )
    if header.worker.decimation != (CARTPOLE_DECIMATION, CARTPOLE_DECIMATION):
        raise ConfigError(
            "Cart-Pole requires decimation = [2, 2]",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.decimation",
        )
    columns = header.worker.layout.columns
    if not float(columns).is_integer():
        raise ConfigError(
            "layout.columns must be an integer count",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.layout.columns",
        )


__all__ = [
    "CARTPOLE_CONTROL_DT",
    "CARTPOLE_DECIMATION",
    "CARTPOLE_ENVIRONMENT_ID",
    "CARTPOLE_MAX_EPISODE_STEPS",
    "CARTPOLE_PHYSICS_DT",
    "CARTPOLE_ROBOT_ID",
    "CARTPOLE_TASK_ID",
    "CARTPOLE_TASK_VERSION",
    "CARTPOLE_TERRAIN_CONFIG_PATH",
    "DEFAULT_CARTPOLE_TERRAIN_CONFIG",
    "DEFAULT_CARTPOLE_TRAINING_CONFIG",
    "CartPoleTaskCfg",
    "CartPoleTaskConfig",
    "CartPoleTrainingCfg",
    "CartPoleTrainingConfig",
    "load_cartpole_terrain_config",
    "load_cartpole_training_config",
    "parse_cartpole_training_config",
]
