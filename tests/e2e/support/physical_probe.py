from __future__ import annotations

import csv
import math
import struct
from dataclasses import replace
from pathlib import Path
from typing import Any

import numpy as np
import pytest

from tests.e2e.support.worker_runner import UE_CMD, UPROJECT
from uerl import ResolvedRunConfig
from uerl.application.run_config import load_run_config_source
from uerl.core.codec import Layout
from uerl.core.config import PresentationMode
from uerl.training import build_launch_overrides, build_run_config

# Literal contract, independent of the production observation/action builder.
JOINTS = tuple(
    f"{segment}_{leg}" for leg in ("rf", "rm", "rr", "lf", "lm", "lr") for segment in ("c1", "thigh", "tibia")
)
DEFAULTS = (0.0, 0.15, -0.30) * 6


def build_probe_config(
    directory: Path,
    slots: int,
    decimation: int,
    *,
    generated_flat: bool = False,
    attach_port: int | None = None,
) -> ResolvedRunConfig:
    base = build_run_config("UERL-PhantomX-Walk-v0")
    overrides = {
        **build_launch_overrides(
            ue_executable=Path(UE_CMD),
            project=Path(UPROJECT),
            map_name="/Engine/Maps/Entry" if generated_flat else base.session.map_path,
            port=attach_port,
            presentation=PresentationMode.NONE,
        ),
        **({"session.mode": "attach"} if attach_port is not None else {}),
        "worker.slot_count": str(slots),
        "worker.run_seed": "0",
        "worker.decimation": f"[{decimation},{decimation}]",
        "task.max_episode_duration_s": "20",
        "logging.run_directory": str(directory),
    }
    source = load_run_config_source("UERL-PhantomX-Walk-v0", None)
    if generated_flat:
        # The production lattice is sized for many robots. Center this small
        # probe explicitly inside its independently declared 24 m flat patch.
        worker = source.registration.worker_config_factory()
        flat = {
            "num_levels": 1,
            "cell_size": [24.0, 24.0],
            "border_width": 1.0,
            "physics_collision": True,
            "tiers": [{"level": 0, "primitive": "plane", "seed": "0", "platform_width": 0.0, "params": {}}],
        }
        # A test-local environment declaration goes through the normal typed
        # resolver. It does not alter the registered production Task.
        source = replace(
            source,
            registration=replace(
                source.registration,
                worker_config_factory=lambda: replace(
                    worker,
                    terrain_config=flat,
                    environment_config={
                        **worker.environment_config,
                        "environment.columns": float(slots),
                        "environment.spacing_x_m": 1.5,
                        "environment.spacing_y_m": 1.5,
                        "environment.origin_x_m": -0.75 * (slots - 1),
                        "environment.origin_y_m": 0.0,
                    },
                ),
            ),
        )
    return source.resolve(overrides).config


def decode_wire_state(
    payload: bytes, layout: Layout, names: tuple[str, ...], slots: int
) -> dict[str, np.ndarray[Any, Any]]:
    result = {}
    assert len(payload) == layout.payload_length
    if layout.kind == "step_result":
        valid = layout.segment("system.state_valid")
        faults = layout.segment("system.slot_fault_code")
        assert struct.unpack_from(f"<{slots}B", payload, valid.offset) == (1,) * slots
        assert struct.unpack_from(f"<{slots}H", payload, faults.offset) == (0,) * slots
    for name in names:
        segment = layout.segment(name)
        count = segment.byte_length // 4
        # Independent literal float32 decode, not the Session adapter decoder.
        values = struct.unpack_from(f"<{count}f", payload, segment.offset)
        result[name] = np.asarray(values).reshape(slots, -1)
        assert np.isfinite(result[name]).all(), name
    return result


def assert_native_exchange(
    path: Path,
    exchanges: list[tuple[int, str, dict[str, np.ndarray[Any, Any]]]],
    decimation: int,
) -> None:
    """Match independent native geometry, staged values and the same wire sequence."""
    required = {
        f"robot.joint.{joint}.{quantity}" for joint in JOINTS for quantity in ("joint_position", "joint_velocity")
    }
    required.update(
        f"robot.body.{joint}.{quantity}[{component}]"
        for joint in JOINTS
        for quantity, width in (("body_pose", 7), ("body_linear_velocity", 3), ("body_angular_velocity", 3))
        for component in range(width)
    )
    with path.open(newline="", encoding="utf-8") as stream:
        columns = ("sequence", "frame", "time", "dt", "phase", "field", "native", "staged")
        rows = list(csv.DictReader(stream, fieldnames=columns))
    assert len(rows) == len(exchanges) * len(required), "missing or extra native physical rows"
    previous_frame: int | None = None
    previous_time: float | None = None
    for index, (sequence, phase, state) in enumerate(exchanges):
        batch = rows[index * len(required) : (index + 1) * len(required)]
        assert {row["field"] for row in batch} == required, "missing or duplicate physical fields"
        assert {int(row["sequence"]) for row in batch} == {sequence}, "wrong physical transaction"
        actual_phases = {row["phase"] for row in batch}
        assert phase in ("step", "reset") and actual_phases == {phase}, f"expected {phase}, got {actual_phases}"
        frames = {int(row["frame"]) for row in batch}
        times = {float(row["time"]) for row in batch}
        assert len(frames) == len(times) == 1, "mixed solver snapshots"
        frame, timestamp = frames.pop(), times.pop()
        assert math.isfinite(timestamp)
        if previous_frame is not None and previous_time is not None:
            expected_steps = decimation if phase == "step" else 0
            assert frame - previous_frame == expected_steps, "wrong completed solver-frame count"
            elapsed = timestamp - previous_time
            expected_elapsed = 0.005 * expected_steps
            assert elapsed == pytest.approx(expected_elapsed, abs=1e-6), f"expected {expected_elapsed}s, got {elapsed}s"
        previous_frame, previous_time = frame, timestamp
        for row in batch:
            assert float(row["dt"]) == pytest.approx(0.005, abs=1e-7)
            native, staged = float(row["native"]), float(row["staged"])
            assert math.isfinite(native) and math.isfinite(staged), f"{row['field']}: {native=}, {staged=}"
            field, component = row["field"], 0
            if field.endswith("]"):
                field, suffix = field.rsplit("[", 1)
                component = int(suffix[:-1])
            received = float(state[field][0, component])
            # 17 decimal digits preserve the exact staged float32 promoted to double.
            assert staged == received, f"staging/wire mismatch: {row['field']}"
            assert native == pytest.approx(received, abs=1e-5, rel=1e-6), row["field"]
