"""Build Run configuration and training curricula without importing the learning runtime."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from typing import TYPE_CHECKING, cast

from ..application.run_config import resolve_run_config
from ..core.config import ResolvedRunConfig

if TYPE_CHECKING:
    from ..core.mdp.managers.curriculum import CurriculumManager
    from ..tasks.registry import TaskRegistry

# Session data and Task math stay on CPU even when the PPO runner uses CUDA.
ENVIRONMENT_DEVICE = "cpu"
TERRAIN_CURRICULUM_TERM = "terrain"


def build_run_config(
    task_id: str,
    *,
    overrides: Mapping[str, str] | None = None,
) -> ResolvedRunConfig:
    """Resolve one registered Task through the shared Config boundary."""

    return resolve_run_config(task_id, None, overrides or {}).config


def build_run_curriculum(
    registry: TaskRegistry, config: ResolvedRunConfig, *, terrain_level: int | None
) -> CurriculumManager | None:
    """Assemble identical terms for training, evaluation and resume preflight.

    Fixing the Worker terrain level disables its adaptive term, not Task terms.
    """
    from ..core.mdp.lib.curriculum import TerrainLevelTerm
    from ..core.mdp.managers.curriculum import CurriculumManager

    worker = config.worker
    manager = registry.create_curriculum(
        config.task_id, config.task, num_envs=worker.slot_count, device=ENVIRONMENT_DEVICE, run_seed=worker.run_seed
    )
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
