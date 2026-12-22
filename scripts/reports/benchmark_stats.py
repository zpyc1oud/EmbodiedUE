"""Reduce completed runs. All stage times are seconds per batched control step."""

from __future__ import annotations

import json
import math
from pathlib import Path
from statistics import fmean, median
from typing import Any

import yaml


def records(path: Path) -> list[dict[str, Any]]:
    return [json.loads(line) for line in path.read_text(encoding="utf8").splitlines()]


def memory_stats(directory: Path) -> dict[str, object]:
    samples = records(directory / "memory.jsonl")
    active = [row for row in samples if row["active"] and "ue_pid" in row]
    if not active:
        raise ValueError("no active UE memory samples; increase the number of steps")
    result: dict[str, object] = {"samples": len(active)}
    elapsed = active[-1]["elapsed_s"] - active[0]["elapsed_s"]
    if elapsed > 0:
        for process in ("python", "ue"):
            counter = process + "_cpu_s"
            result[process + "_mean_cores"] = (active[-1][counter] - active[0][counter]) / elapsed
    for key in ("python_private", "python_rss", "ue_private", "ue_rss", "cuda_allocated", "cuda_reserved"):
        values = [row[key] for row in active if row.get(key) is not None]
        if values:
            result[key] = {
                "median_mib": median(values) / 2**20,
                "peak_mib": max(values) / 2**20,
                "whole_run_peak_mib": max(row[key] for row in samples if row.get(key) is not None) / 2**20,
            }
    return result


def worker_stats(directory: Path, warmup: int, steps: int) -> dict[str, float]:
    rows = [r for r in records(directory / "worker_stage_latency.jsonl") if r["request_type"] == "step"]
    if len(rows) != steps + warmup or not steps:
        raise ValueError(f"expected {steps + warmup} worker steps, got {len(rows)}")
    rows = rows[warmup:]
    return {key: fmean(r[key] for r in rows) for key in rows[0] if key.endswith("_s")}


def train_stats(directory: Path, warmup: int, iterations: int) -> dict[str, Any]:
    from tensorboard.backend.event_processing.event_accumulator import EventAccumulator

    cfg = yaml.safe_load((directory / "resolved_config.yaml").read_text(encoding="utf8"))["resolved_config"]
    slots = cfg["worker"]["slot_count"]
    length = cfg["runner"]["rollout_length"]
    stages = records(directory / "stage_latency.jsonl")
    if (
        not 0 <= warmup < iterations
        or len(stages) != iterations
        or any(r["steps"] != length or r["iteration"] != i for i, r in enumerate(stages))
    ):
        raise ValueError("incomplete rollout timing or invalid warmup")
    events = EventAccumulator(str(directory / "rsl_rl"), size_guidance={"scalars": 0}).Reload()

    def times(tag: str) -> list[float]:
        entries = events.Scalars("Perf/" + tag)
        if [e.step for e in entries] != list(range(iterations)) or any(
            not math.isfinite(e.value) or e.value <= 0 for e in entries
        ):
            raise ValueError(f"invalid {tag} samples")
        return [e.value for e in entries[warmup:]]

    collect = times("collection_time")
    learn = times("learning_time")
    periods = [a + b for a, b in zip(collect, learn, strict=True)]
    windows = stages[warmup:]
    return {
        "task": cfg["task_id"],
        "git_identity": yaml.safe_load((directory / "manifest.yaml").read_text(encoding="utf8"))["git_identity"],
        "decimation": cfg["worker"]["decimation"],
        "physics_dt": cfg["worker"]["physics_dt"],
        "slots": slots,
        "device": cfg["runner"]["device"],
        "seed": cfg["worker"]["run_seed"],
        "warmup_iterations": warmup,
        "steps": length * len(windows),
        "rollout_length": length,
        "slot_transitions_per_wall_second": slots * length / fmean(periods),
        "iteration_fps": [slots * length / t for t in periods],
        "collection_s": fmean(collect) / length,
        "learning_s": fmean(learn) / length,
        "stage_mean_s": {k: fmean(row["stage_mean_s"][k] for row in windows) for k in windows[0]["stage_mean_s"]},
        "worker_mean_s": worker_stats(directory, warmup * length, len(windows) * length),
        "memory": memory_stats(directory),
    }
