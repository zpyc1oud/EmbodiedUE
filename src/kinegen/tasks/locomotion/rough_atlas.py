from __future__ import annotations

import math
from collections.abc import Callable
from typing import TYPE_CHECKING

from kinegen.core.config import SessionConfig
from kinegen.core.config.atlas import ATLAS_ID
from kinegen.core.config.robot import RobotSpec
from kinegen.core.mdp.terms import EventTermCfg

if TYPE_CHECKING:
    import torch

    from kinegen.core.mdp.managers.curriculum import CurriculumManager

ROUGH_ATLAS_MAP_PATH = "/Game/Go2Rough/L_Go2Rough"
ROUGH_ATLAS_ROWS = 10
ROUGH_ATLAS_COLUMNS = 20
ROUGH_ATLAS_TILE_SIZE_M = 8.0
ROUGH_ATLAS_MAX_INIT_LEVEL = 5

ROUGH_ATLAS_ENV_CONFIG: dict[str, float] = {
    "atlas.rows": float(ROUGH_ATLAS_ROWS),
    "atlas.columns": float(ROUGH_ATLAS_COLUMNS),
    "atlas.allow_shared_static": 1.0,
    "atlas_column": -1.0,
}


def rough_atlas_session_config() -> SessionConfig:
    return SessionConfig(map_path=ROUGH_ATLAS_MAP_PATH)


def rough_terrain_levels(
    *,
    num_envs: int,
    max_episode_length_s: float,
    pose_field: str,
    device: str,
    run_seed: int,
    completion: Callable[[torch.Tensor], torch.Tensor] | None = None,
) -> CurriculumManager:
    from kinegen.core.mdp.lib.curriculum import MapTerrainLevels
    from kinegen.core.mdp.managers.curriculum import CurriculumManager

    return CurriculumManager(
        {
            "terrain": MapTerrainLevels(
                num_envs=num_envs,
                num_levels=ROUGH_ATLAS_ROWS,
                terrain_size_x=ROUGH_ATLAS_TILE_SIZE_M,
                max_episode_length_s=max_episode_length_s,
                max_init_terrain_level=ROUGH_ATLAS_MAX_INIT_LEVEL,
                pose_field=pose_field,
                completion=completion,
                device=device,
                seed=run_seed,
            )
        }
    )


def rough_spawn_event(spec: RobotSpec, *, yaw_limit: float = math.pi) -> EventTermCfg:
    from kinegen.core.mdp.lib.events import reset_root_state_uniform

    return EventTermCfg(
        func=reset_root_state_uniform,
        mode="reset",
        params={
            "robot_spec": spec,
            "pose_range": {"x": (-0.5, 0.5), "y": (-0.5, 0.5), "yaw": (-yaw_limit, yaw_limit)},
        },
    )


__all__ = [
    "ATLAS_ID",
    "ROUGH_ATLAS_COLUMNS",
    "ROUGH_ATLAS_ENV_CONFIG",
    "ROUGH_ATLAS_MAP_PATH",
    "ROUGH_ATLAS_MAX_INIT_LEVEL",
    "ROUGH_ATLAS_ROWS",
    "ROUGH_ATLAS_TILE_SIZE_M",
    "rough_atlas_session_config",
    "rough_spawn_event",
    "rough_terrain_levels",
]
