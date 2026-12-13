"""Exercise the platform's procedural Worker independently of the bundled flat task."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import replace

from uerl.application.run_config import load_run_config_source
from uerl.core.config import ResolvedRunConfig
from uerl.tasks.phantomx import PHANTOMX_TASK_ID


def terrain_config() -> dict[str, object]:
    """Return one compact config containing every supported UE primitive."""

    return {
        "num_levels": 3,
        "cell_size": [4.0, 4.0],
        "border_width": 0.5,
        "physics_collision": True,
        "tiers": [
            {"level": 0, "primitive": "plane", "seed": "11", "platform_width": 1.0, "params": {}},
            {
                "level": 1,
                "primitive": "heightfield",
                "seed": "22",
                "platform_width": 1.0,
                "params": {
                    "noise_range": [0.01, 0.06],
                    "noise_step": 0.01,
                    "horizontal_scale": 0.5,
                    "vertical_scale": 0.005,
                    "downsampled_scale": None,
                },
            },
            {
                "level": 2,
                "primitive": "boxes",
                "seed": "33",
                "platform_width": 1.0,
                "params": {"grid_width": 0.5, "grid_height_range": [0.025, 0.1], "holes": False},
            },
        ],
    }


def isolated_terrain_run(overrides: Mapping[str, str]) -> ResolvedRunConfig:
    """Use the stock robot and task, but configure three isolated 5 m tiles per Slot."""

    source = load_run_config_source(PHANTOMX_TASK_ID, None)
    worker = replace(
        source.registration.worker_config_factory(),
        environment_id="uerl.environment.slot_isolated",
        environment_config={
            "environment.spacing_x_m": 16.0,
            "environment.spacing_y_m": 6.0,
            "environment.columns": 8.0,
            "environment.origin_x_m": 10.0,
            "environment.origin_y_m": 10.0,
        },
        terrain_config=terrain_config(),
    )
    registration = replace(
        source.registration, environment_id=worker.environment_id, worker_config_factory=lambda: worker
    )
    return (
        replace(source, registration=registration)
        .resolve({"session.map_path": "/Engine/Maps/Entry", **overrides})
        .config
    )
