"""Shared training YAML configspec partitions and loaders reused by tasks."""

from __future__ import annotations

from collections.abc import Mapping
from pathlib import Path
from typing import Literal

import yaml

from ...errors import ConfigError
from .configspec import MISSING, configspec, spec_field
from .terrain_spec import parse_terrain_config
from .yaml_loader import load_unique_yaml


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


def validate_obs_group_names(groups: RslRlObsGroupsCfg) -> None:
    """Reject blank observation group names that configspec cannot yet constrain."""

    for group_name in ("actor", "critic"):
        values = getattr(groups, group_name)
        for index, item in enumerate(values):
            if not item:
                raise ConfigError(
                    "observation groups must be non-empty string lists",
                    code="CONFIG_OUT_OF_RANGE",
                    path=f"runner.parameters.obs_groups.{group_name}[{index}]",
                )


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


def load_terrain_yaml(path: Path, *, label: str) -> dict[str, object]:
    """Load and validate a Python-owned terrain profile YAML file."""

    try:
        text = path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise ConfigError(
            f"{label} not found at {path}",
            code="CONFIG_NOT_FOUND",
            path=str(path),
        ) from exc
    document = load_yaml_mapping(text, source=str(path), label=label)
    return parse_terrain_config(document)


__all__ = [
    "RobotRefCfg",
    "RslRlObsGroupsCfg",
    "RslRlRunnerCfg",
    "RslRlRunnerParametersCfg",
    "SharedWorldLayoutCfg",
    "SharedWorldWorkerCfg",
    "load_terrain_yaml",
    "load_yaml_mapping",
    "validate_obs_group_names",
]
