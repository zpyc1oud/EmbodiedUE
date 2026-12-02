"""Define the typed Cart-Pole task parameters and YAML configspec loading."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from math import ceil
from pathlib import Path
from typing import cast

from ...assets.robots import get_robot_asset
from ...core.config.configspec import MISSING, configspec, from_mapping, spec_field, to_dict
from ...core.config.models import DirectTaskConfig, RslRlRunnerConfig, WorkerConfig, validate_decimation_int32_range
from ...core.config.paths import repository_config_root
from ...core.config.robot import (
    RobotConfig,
    RobotSpec,
    RobotTopology,
    merge_robot_spec,
)
from ...core.config.training_spec import (
    RobotRefCfg,
    RslRlObsGroupsCfg,
    RslRlRunnerCfg,
    RslRlRunnerParametersCfg,
    SharedWorldWorkerCfg,
    load_terrain_yaml,
    load_yaml_mapping,
    validate_obs_group_names,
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


@dataclass(frozen=True, slots=True)
class CartPoleTaskConfig(DirectTaskConfig):
    """Store the typed Cart-Pole action, termination, timeout, and reward settings."""

    state_requirements: tuple[str, ...] = ()
    action_schema: tuple[str, ...] = ()
    max_episode_steps: int = CARTPOLE_MAX_EPISODE_STEPS
    slot_fault_reward: float = -2.0
    max_cart_position: float = 3.0
    pole_angle_limit: float = math.pi / 2
    action_clip: float = 1.0
    rew_scale_alive: float = 1.0
    rew_scale_terminated: float = -2.0
    rew_scale_pole_pos: float = -1.0
    rew_scale_cart_vel: float = -0.01
    rew_scale_pole_vel: float = -0.005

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
class CartPoleTrainingConfig:
    """Hold the asset-library Cart-Pole Robot and YAML task partitions."""

    robot_asset_path: str
    robot_config_path: Path
    robot_config: RobotConfig
    task: CartPoleTaskConfig
    worker: WorkerConfig
    runner: RslRlRunnerConfig

    def resolve_robot_spec(self, topology: Mapping[str, object]) -> RobotSpec:
        """Bind the configured Robot semantics to one UE topology response."""
        return merge_robot_spec(self.robot_config, RobotTopology.from_response(topology))


@configspec
class CartPoleRewardCfg:
    """Reward scale partition under ``task.reward``."""

    alive: float = spec_field(MISSING, finite=True)
    terminated: float = spec_field(MISSING, finite=True)
    pole_position: float = spec_field(MISSING, finite=True)
    cart_velocity: float = spec_field(MISSING, finite=True)
    pole_velocity: float = spec_field(MISSING, finite=True)


@configspec
class CartPoleTaskCfg:
    """YAML task partition for Direct Cart-Pole."""

    max_episode_steps: int = spec_field(MISSING, gt=0, integral=True)
    slot_fault_reward: float = spec_field(MISSING, finite=True)
    max_cart_position: float = spec_field(MISSING, gt=0.0, finite=True)
    pole_angle_limit: float = spec_field(MISSING, gt=0.0, finite=True)
    action_clip: float = spec_field(MISSING, gt=0.0, finite=True)
    reward: CartPoleRewardCfg = MISSING


@configspec
class CartPoleTrainingCfg:
    """Top-level Cart-Pole training YAML document."""

    robot: RobotRefCfg = MISSING
    task: CartPoleTaskCfg = MISSING
    worker: SharedWorldWorkerCfg = MISSING
    runner: RslRlRunnerCfg = MISSING


def load_cartpole_training_config(path: Path | None = None) -> CartPoleTrainingConfig:
    """Load training YAML through configspec and assemble runtime partitions."""

    config_path = DEFAULT_CARTPOLE_TRAINING_CONFIG if path is None else path
    try:
        text = config_path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise ConfigError(
            f"Cart-Pole training config not found at {config_path}",
            code="CONFIG_NOT_FOUND",
            path=str(config_path),
        ) from exc
    return parse_cartpole_training_config(text, source=str(config_path))


def parse_cartpole_training_config(
    text: str,
    *,
    source: str = "<string>",
) -> CartPoleTrainingConfig:
    """Parse Cart-Pole training YAML with ``from_mapping`` validation."""

    document = load_yaml_mapping(text, source=source, label="Cart-Pole training config")
    cfg = from_mapping(CartPoleTrainingCfg, document)
    return _assemble_cartpole_training_config(cfg)


def load_cartpole_terrain_config(path: Path | None = None) -> Mapping[str, object]:
    """Load the flat shared-world plane under CartPole slots."""

    return load_terrain_yaml(
        DEFAULT_CARTPOLE_TERRAIN_CONFIG if path is None else path,
        label="Cart-Pole terrain config",
    )


def _assemble_cartpole_training_config(cfg: CartPoleTrainingCfg) -> CartPoleTrainingConfig:
    """Apply Cart-Pole invariants and build runtime Worker/Task/runner objects."""

    _validate_cartpole_invariants(cfg)
    if not cfg.robot.asset_path.startswith("/Game/"):
        raise ConfigError(
            "robot.asset_path must be a UE object path under /Game/",
            code="CONFIG_OUT_OF_RANGE",
            path="robot.asset_path",
        )
    robot_asset = get_robot_asset(cfg.robot.asset)
    if cfg.robot.asset_path != robot_asset.asset_path:
        raise ConfigError(
            f"robot.asset_path must equal {robot_asset.asset_path!r} for {cfg.robot.asset!r}",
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
    validate_obs_group_names(cfg.runner.parameters.obs_groups)
    validate_decimation_int32_range(cfg.worker.decimation)

    terrain_config = load_cartpole_terrain_config()
    environment_config = _shared_world_layout(
        slot_count=cfg.worker.slot_count,
        columns=int(cfg.worker.layout.columns),
        terrain_config=terrain_config,
        trace_start_z_m=cfg.worker.layout.trace_start_z_m,
        trace_depth_m=cfg.worker.layout.trace_depth_m,
    )
    task = CartPoleTaskConfig(
        max_episode_steps=cfg.task.max_episode_steps,
        slot_fault_reward=cfg.task.slot_fault_reward,
        max_cart_position=cfg.task.max_cart_position,
        pole_angle_limit=cfg.task.pole_angle_limit,
        action_clip=cfg.task.action_clip,
        rew_scale_alive=cfg.task.reward.alive,
        rew_scale_terminated=cfg.task.reward.terminated,
        rew_scale_pole_pos=cfg.task.reward.pole_position,
        rew_scale_cart_vel=cfg.task.reward.cart_velocity,
        rew_scale_pole_vel=cfg.task.reward.pole_velocity,
    )
    worker = WorkerConfig(
        slot_count=cfg.worker.slot_count,
        physics_dt=cfg.worker.physics_dt,
        decimation=cfg.worker.decimation,
        environment_id=CARTPOLE_ENVIRONMENT_ID,
        robot_id=CARTPOLE_ROBOT_ID,
        environment_config=environment_config,
        robot_asset_path=cfg.robot.asset_path,
        robot_config_path=Path(cfg.robot.asset),
        robot_semantics=robot_config,
        robot_config={},
        run_seed=cfg.worker.run_seed,
        terrain_config=terrain_config,
        terrain_config_path=Path(CARTPOLE_TERRAIN_CONFIG_PATH),
    )
    runner = RslRlRunnerConfig(
        rollout_length=cfg.runner.rollout_length,
        max_iterations=cfg.runner.max_iterations,
        device=cfg.runner.device,
        parameters=to_dict(cfg.runner.parameters),
    )
    return CartPoleTrainingConfig(
        robot_asset_path=cfg.robot.asset_path,
        robot_config_path=Path(cfg.robot.asset),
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


def _validate_cartpole_invariants(cfg: CartPoleTrainingCfg) -> None:
    """Enforce Cart-Pole fixed step baseline and shared-world columns integrity."""

    if cfg.task.max_episode_steps != CARTPOLE_MAX_EPISODE_STEPS:
        raise ConfigError(
            "Cart-Pole requires a five-second episode at 60 Hz",
            code="CONFIG_OUT_OF_RANGE",
            path="task.max_episode_steps",
        )
    if not math.isclose(cfg.worker.physics_dt, CARTPOLE_PHYSICS_DT, rel_tol=0.0, abs_tol=1.0e-12):
        raise ConfigError(
            "Cart-Pole requires physics_dt = 1/120",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.physics_dt",
        )
    if cfg.worker.decimation != (CARTPOLE_DECIMATION, CARTPOLE_DECIMATION):
        raise ConfigError(
            "Cart-Pole requires decimation = [2, 2]",
            code="CONFIG_OUT_OF_RANGE",
            path="worker.decimation",
        )
    columns = cfg.worker.layout.columns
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
    "RobotRefCfg",
    "RslRlObsGroupsCfg",
    "RslRlRunnerCfg",
    "RslRlRunnerParametersCfg",
    "SharedWorldWorkerCfg",
    "load_cartpole_terrain_config",
    "load_cartpole_training_config",
    "parse_cartpole_training_config",
]
