"""Resolve training choices before starting a Worker or loading the learning runtime."""

from __future__ import annotations

import math
from collections.abc import Sequence
from dataclasses import dataclass
from typing import TYPE_CHECKING, cast

from ..core.config import ResolvedRunConfig
from ..core.config._coercion import is_strict_number
from ..core.config.atlas import AtlasRoutes
from ..errors import ConfigError

if TYPE_CHECKING:
    from ..core.mdp.managers.curriculum import CurriculumManager
    from ..tasks.registry import TaskRegistry

ENVIRONMENT_DEVICE = "cpu"
TERRAIN_CURRICULUM_TERM = "terrain"


PHANTOMX_PHYSICAL_TIME_OBJECTIVE = "phantomx_physical_time_v1"
DEFAULT_MLP_CLASS = "rsl_rl.models.mlp_model:MLPModel"
_DEFAULT_PPO_CLASS = "rsl_rl.algorithms.ppo:PPO"

_TIME_PPO_CLASS = "kinegen.training.rsl_rl.time_aware_ppo:TimeAwarePPO"
_FAST_PPO_CLASS = "kinegen.training.rsl_rl.fast_ppo:FastPPO"
_DEBUG_ALGORITHM_OVERRIDES = {
    _DEFAULT_PPO_CLASS: "kinegen.training.rsl_rl.debug_ppo:DebugPPO",
    _TIME_PPO_CLASS: "kinegen.training.rsl_rl.debug_ppo:DebugTimeAwarePPO",
}
_STEP_ALGORITHMS = {
    "PPO",
    "rsl_rl.algorithms.PPO",
    _DEFAULT_PPO_CLASS.replace(":", "."),
    "kinegen.training.rsl_rl.FastPPO",
    _FAST_PPO_CLASS.replace(":", "."),
    _DEBUG_ALGORITHM_OVERRIDES[_DEFAULT_PPO_CLASS].replace(":", "."),
}
_TIME_ALGORITHMS = {
    _TIME_PPO_CLASS.replace(":", "."),
    _DEBUG_ALGORITHM_OVERRIDES[_TIME_PPO_CLASS].replace(":", "."),
}
_ALGORITHM_PATH = "runner.parameters.algorithm_class_name"


@dataclass(frozen=True, slots=True)
class TrainingAlgorithm:
    configured: str
    effective: str
    objective: str
    reference_dt_s: float | None


def resolve_training_algorithm(config: ResolvedRunConfig, *, debug_enabled: bool = False) -> TrainingAlgorithm:
    parameters = config.runner.parameters
    configured = str(parameters.get("algorithm_class_name", _DEFAULT_PPO_CLASS))
    dt = config.task.reference_dt_s
    if dt is not None and (not is_strict_number(dt) or not math.isfinite(dt) or dt <= 0.0):
        raise ConfigError("expected a finite positive interval", path="task.reference_dt_s")
    key = configured.replace(":", ".")
    objective = "external_unverified"
    if key in _STEP_ALGORITHMS:
        if dt is not None:
            raise ConfigError(
                f"{configured} cannot apply task.reference_dt_s={dt}; use {_TIME_PPO_CLASS} for physical time",
                path=_ALGORITHM_PATH,
                code="INCOMPATIBLE_ALGORITHM",
            )
        objective = "per_step"
    elif key in _TIME_ALGORITHMS:
        if dt is None:
            raise ConfigError(
                f"{configured} requires task.reference_dt_s; use {_DEFAULT_PPO_CLASS} for a per-step objective",
                path=_ALGORITHM_PATH,
                code="INCOMPATIBLE_ALGORITHM",
            )
        objective = PHANTOMX_PHYSICAL_TIME_OBJECTIVE

    effective = _FAST_PPO_CLASS if configured == _DEFAULT_PPO_CLASS else configured
    if debug_enabled:
        if configured not in _DEBUG_ALGORITHM_OVERRIDES:
            raise ConfigError(
                "training debug supports the pinned PPO and TimeAwarePPO algorithms", path=_ALGORITHM_PATH
            )
        for model in ("actor", "critic"):
            field = f"{model}_class_name"
            if parameters.get(field, DEFAULT_MLP_CLASS) != DEFAULT_MLP_CLASS:
                raise ConfigError("training debug requires the pinned MLPModel", path=f"runner.parameters.{field}")
        effective = _DEBUG_ALGORITHM_OVERRIDES[configured]
    return TrainingAlgorithm(configured, effective, objective, dt)


def build_run_curriculum(
    registry: TaskRegistry, config: ResolvedRunConfig, *, terrain_level: int | None
) -> CurriculumManager | None:
    from ..core.mdp.lib.curriculum import TerrainLevelTerm
    from ..core.mdp.managers.curriculum import CurriculumManager

    worker = config.worker
    manager = registry.create_curriculum(
        config.task_id, config.task, num_envs=worker.slot_count, device=ENVIRONMENT_DEVICE, run_seed=worker.run_seed
    )
    atlas = AtlasRoutes.from_worker(worker)
    if atlas:
        import torch

        atlas_terms = dict(manager.terms) if manager else {}
        fixed = None
        if terrain_level is not None:
            if not 0 <= terrain_level < atlas.rows:
                raise ConfigError("terrain level outside atlas", path="terrain_level")
            atlas_terms.pop(TERRAIN_CURRICULUM_TERM, None)
            fixed = torch.full((worker.slot_count,), terrain_level, dtype=torch.uint16, device=ENVIRONMENT_DEVICE)
        elif manager is None or manager.terrain_levels() is None:
            fixed = torch.tensor(atlas.initial, dtype=torch.uint16, device=ENVIRONMENT_DEVICE)
        return CurriculumManager(atlas_terms, fixed_levels=fixed)
    terrain = worker.terrain_config
    if terrain_level is not None or not terrain:
        return manager

    terms = {} if manager is None else manager.terms
    if TERRAIN_CURRICULUM_TERM in terms:
        raise ValueError("curriculum manager already registers a terrain term")
    term = TerrainLevelTerm(
        num_levels=cast(int, terrain["num_levels"]),
        num_envs=worker.slot_count,
        terrain_size_x=float(cast(Sequence[float], terrain["cell_size"])[0]),
        device=ENVIRONMENT_DEVICE,
        seed=worker.run_seed,
    )
    return CurriculumManager({**terms, TERRAIN_CURRICULUM_TERM: term})
