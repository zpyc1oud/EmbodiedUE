"""Root-relative height maps sampled by the native ground-ray provider."""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import TYPE_CHECKING, Literal

from .contracts import InputSpec, ResolvedInput
from .ray_ground import RayGroundFactory

if TYPE_CHECKING:
    import numpy as np
    from numpy.typing import NDArray


@dataclass(frozen=True)
class HeightMap:
    """Yaw-aligned XY grid in metres, with X varying fastest as in GridPatternCfg."""

    size: tuple[float, float] = (1.6, 1.0)
    resolution: float = 0.1
    start_height_m: float = 2.0
    end_depth_m: float = 4.0
    output: Literal["height", "clearance"] = "clearance"

    def offsets(self) -> tuple[tuple[float, float], ...]:
        if not math.isfinite(self.resolution) or self.resolution <= 0:
            raise ValueError("resolution must be finite and positive")

        def axis(length: float) -> list[float]:
            if not math.isfinite(length) or length < 0:
                raise ValueError("grid dimensions must be finite and nonnegative")
            steps = round(length / self.resolution)
            if not math.isclose(steps * self.resolution, length, abs_tol=1e-9):
                raise ValueError("grid size must be a multiple of resolution")
            return [(i - steps / 2) * self.resolution for i in range(steps + 1)]

        xs, ys = map(axis, self.size)
        return tuple((x, y) for y in ys for x in xs)

    def resolve(self, name: str, *, attachment: str = "root", ground: str = "ground") -> ResolvedInput:
        """Height is ground Z minus sensor Z. Clearance has the opposite sign."""
        return RayGroundFactory().validate(
            InputSpec(
                name,
                "uerl.ray_ground",
                1,
                attachment=attachment,
                scene_bindings=(ground,),
                parameters={
                    "offsets_m": self.offsets(),
                    "alignment": "yaw",
                    "output": self.output,
                    "start_height_m": self.start_height_m,
                    "end_depth_m": self.end_depth_m,
                },
            )
        )

    def sample_local(
        self,
        heights: NDArray[np.float32],
        tile_ids: NDArray[np.int64],
        poses: NDArray[np.float32],
        *,
        cell_size_m: float,
        offset_m: float = 0.0,
    ) -> tuple[NDArray[np.float32], NDArray[np.bool_]]:
        """Sample a centered [tile, y, x] raster in metres at tile-local xyz + xyzw poses.

        The raster stores ground Z relative to each tile origin. Cells are sampled
        by containment to preserve stair edges. Missing hits return NaN and a false mask.
        A memory-mapped array works without loading a copy of the whole atlas.
        """
        import numpy as np

        if heights.ndim != 3 or min(heights.shape) < 1 or not math.isfinite(cell_size_m) or cell_size_m <= 0:
            raise ValueError("expected a nonempty height raster and positive cell size")
        if tile_ids.ndim != 1 or poses.shape != (len(tile_ids), 7) or not np.isfinite(poses).all():
            raise ValueError("expected one finite xyz + xyzw pose per tile id")
        if np.any((tile_ids < 0) | (tile_ids >= heights.shape[0])):
            raise ValueError("tile id outside the raster")
        x, y, z, qx, qy, qz, qw = poses.T
        yaw = np.arctan2(2 * (qw * qz + qx * qy), 1 - 2 * (qy * qy + qz * qz))
        c, s = np.cos(yaw)[:, None], np.sin(yaw)[:, None]
        dx, dy = np.asarray(self.offsets(), dtype=np.float32).T
        _, h, w = heights.shape
        ix = np.floor((x[:, None] + c * dx - s * dy) / cell_size_m + w / 2).astype(np.int64)
        iy = np.floor((y[:, None] + s * dx + c * dy) / cell_size_m + h / 2).astype(np.int64)
        inside = (ix >= 0) & (ix < w) & (iy >= 0) & (iy < h)
        ground = heights[tile_ids[:, None], iy.clip(0, h - 1), ix.clip(0, w - 1)]
        clearance = z[:, None] - ground
        valid = inside & np.isfinite(ground) & (clearance >= -self.start_height_m) & (clearance <= self.end_depth_m)
        values = -clearance if self.output == "height" else clearance
        return np.where(valid, values - offset_m, np.nan).astype(np.float32), valid
