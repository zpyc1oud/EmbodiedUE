"""Deterministic Python reference replay against the shared PolicyCore golden fixture."""

from __future__ import annotations

import json
import math
from pathlib import Path
from typing import Any

import pytest

pytestmark = pytest.mark.l1_fast

_FIXTURE_PATH = Path(__file__).resolve().parent / "fixtures" / "policy_core_replay" / "golden_trajectory.json"


def _smoothstep(alpha: float) -> float:
    clamped = max(0.0, min(1.0, alpha))
    return clamped * clamped * (3.0 - 2.0 * clamped)


def test_policy_core_golden_replay_matches_python_reference() -> None:
    """Replay the shared JSON trajectory through the Python reference equations."""

    fixture: dict[str, Any] = json.loads(_FIXTURE_PATH.read_text(encoding="utf-8"))
    assert fixture["schema_version"] == 1

    blend_target = float(fixture["blend_target"])
    blend_duration = float(fixture["blend_duration"])
    min_window = float(fixture["min_window"])
    max_window = float(fixture["max_window"])
    baseline = [float(v) for v in fixture["baseline_targets"]]
    timing_tol = max(1.0e-7, max_window * 1.0e-5)

    last_solver_time = float(fixture["initial_solver_time"])
    accum_phys = 0.0
    blend_elapsed = 0.0
    blend_active = blend_duration > 0.0
    current_weight = 0.0 if blend_active else blend_target

    steps: list[dict[str, Any]] = fixture["steps"]
    assert len(steps) == 10

    for entry in steps:
        step_idx = int(entry["step"])
        dt = float(entry["dt"])
        solver_time = float(entry["solver_time"])
        phys_delta = solver_time - last_solver_time
        last_solver_time = solver_time
        assert phys_delta > 0.0
        accum_phys += phys_delta

        should_step = accum_phys >= min_window - timing_tol
        overrun = should_step and (accum_phys > max_window + timing_tol)

        if blend_active:
            blend_elapsed += max(0.0, dt)
            alpha = max(0.0, min(1.0, blend_elapsed / blend_duration))
            current_weight = blend_target * _smoothstep(alpha)
            if alpha >= 1.0:
                current_weight = blend_target
                blend_active = False

        raw_targets = [float(v) for v in entry["raw_targets"]]
        blended = [b + (t - b) * current_weight for b, t in zip(baseline, raw_targets, strict=True)]
        cmd_si = float(entry["cmd_ue_cm_s"]) / 100.0

        expected: dict[str, Any] = entry["expected"]
        assert should_step is bool(expected["should_step"]), f"step {step_idx}: should_step mismatch"
        assert overrun is bool(expected["overrun"]), f"step {step_idx}: overrun mismatch"
        assert math.isclose(current_weight, float(expected["blend_weight"]), abs_tol=1e-5), (
            f"step {step_idx}: blend_weight mismatch"
        )
        for ch, (got, want) in enumerate(zip(blended, expected["blended_targets"], strict=True)):
            assert math.isclose(got, float(want), abs_tol=1e-5), (
                f"step {step_idx} ch {ch}: blended_target got={got} want={want}"
            )
        assert math.isclose(cmd_si, float(expected["cmd_si_m_s"]), abs_tol=1e-5), (
            f"step {step_idx}: cmd_si_m_s mismatch"
        )

        if should_step:
            accum_phys = 0.0
