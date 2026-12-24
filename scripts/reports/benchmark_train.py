"""Run real PPO iterations with worker, Python and memory telemetry."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from kinegen.cli import train
from scripts.reports.benchmark_memory import record_memory
from scripts.reports.benchmark_stats import train_stats


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--task", required=True)
    parser.add_argument("--num-envs", type=int, required=True)
    parser.add_argument("--iterations", type=int, default=10)
    parser.add_argument("--warmup-iterations", type=int, default=2)
    parser.add_argument("--device", default="cpu")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--run-dir", type=Path, required=True)
    args = parser.parse_args(argv)
    if args.run_dir.exists() or not 0 <= args.warmup_iterations < args.iterations or args.num_envs < 1:
        parser.error("use a new run directory and positive counts")
    with record_memory(args.run_dir, args.run_dir / "stage_latency.jsonl"):
        status = train.main(
            [
                "--task",
                args.task,
                "--num-envs",
                str(args.num_envs),
                "--device",
                args.device,
                "--seed",
                str(args.seed),
                "--max-iterations",
                str(args.iterations),
                "--run-dir",
                str(args.run_dir),
                "--logging.enable_perf_log",
                "true",
            ]
        )
    if status:
        return status
    report = train_stats(args.run_dir, args.warmup_iterations, args.iterations)
    (args.run_dir / "benchmark.json").write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf8")
    print(f"[BENCHMARK] {report['slot_transitions_per_wall_second']:.1f} transitions/s")
    return 0
