"""Static slot routing negotiated with the authored terrain Worker."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, cast

from ...errors import SessionError
from .models import WorkerConfig

ATLAS_ID = "uerl.environment.authored_terrain_atlas"


def atlas_columns(slot_count: int, width: int) -> tuple[int, ...]:
    """Assign contiguous groups of slots to fixed terrain families."""
    return tuple(i * width // slot_count for i in range(slot_count))


def terrain_level_count(worker: WorkerConfig) -> int:
    routes = AtlasRoutes.from_worker(worker)
    return routes.rows if routes else cast(int, worker.terrain_config.get("num_levels", 0))


@dataclass(frozen=True, slots=True)
class AtlasRoutes:
    rows: int
    width: int
    initial: tuple[int, ...]
    columns: tuple[int, ...]

    def scalars(self, worker: WorkerConfig, start: int = 0, end: int | None = None) -> dict[str, object]:
        result = {
            k: v
            for k, v in worker.environment_config.items()
            if not k.startswith("atlas.slot.") and k != "atlas_column"
        }
        for i, (row, column) in enumerate(zip(self.initial[start:end], self.columns[start:end], strict=True)):
            result[f"atlas.slot.{i}"] = float(row * self.width + column)
        return result

    @classmethod
    def from_worker(cls, worker: WorkerConfig) -> AtlasRoutes | None:
        if worker.environment_id != ATLAS_ID:
            return None
        if worker.terrain_config:
            raise SessionError("atlas route cannot also use procedural terrain")

        def scalar(name: str, low: int, high: int) -> int:
            value: Any = worker.environment_config.get(f"atlas.{name}")
            if type(value) not in (float, int) or not low <= value <= high or value != int(value):
                raise SessionError(f"invalid authored atlas scalar: {name}")
            return int(value)

        rows, width = scalar("rows", 1, 64), scalar("columns", 1, 64)
        n = worker.slot_count
        if not any(k.startswith("atlas.slot.") for k in worker.environment_config):
            fixed = worker.environment_config.get("atlas_column", -1)
            if fixed == -1:
                return cls(rows, width, (0,) * n, atlas_columns(n, width))
            if (
                isinstance(fixed, bool)
                or not isinstance(fixed, (int, float))
                or not 0 <= fixed < width
                or fixed != int(fixed)
            ):
                raise SessionError("invalid authored atlas column")
            return cls(rows, width, (0,) * n, (int(fixed),) * n)
        keys = tuple(scalar(f"slot.{i}", 0, rows * width - 1) for i in range(n))
        return cls(rows, width, tuple(k // width for k in keys), tuple(k % width for k in keys))
