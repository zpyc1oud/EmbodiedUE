"""Run each environment count in a fresh process. Reverse order on alternate repeats."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

import yaml


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--task", required=True)
    parser.add_argument("--num-envs", type=int, nargs="+", required=True)
    parser.add_argument("--mode", choices=("runtime", "train", "both"), default="both")
    parser.add_argument("--iterations", type=int, default=10)
    parser.add_argument("--warmup-iterations", type=int, default=2)
    parser.add_argument("--steps", type=int, default=144)
    parser.add_argument("--warmup-steps", type=int, default=48)
    parser.add_argument("--device", default="cpu")
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    if (
        min(args.num_envs) < 1
        or len(set(args.num_envs)) != len(args.num_envs)
        or args.repeats < 1
        or args.output.exists()
    ):
        parser.error("use distinct positive counts, positive repeats and a new output directory")
    args.output.mkdir(parents=True)
    results = []
    modes = ("runtime", "train") if args.mode == "both" else (args.mode,)
    for repeat in range(args.repeats):
        counts = reversed(args.num_envs) if repeat % 2 else args.num_envs
        for n in counts:
            for mode in modes:
                base = args.output / f"{mode}-{n}-{repeat}"
                cmd = [
                    sys.executable,
                    str(Path(__file__).resolve().parents[1] / "dev.py"),
                    "bench",
                    mode,
                    "--task",
                    args.task,
                    "--num-envs",
                    str(n),
                ]
                if mode == "runtime":
                    path = base.with_suffix(".yaml")
                    cmd += ["--output", str(path), "--steps", str(args.steps), "--warmup-steps", str(args.warmup_steps)]
                else:
                    path = base / "benchmark.json"
                    cmd += [
                        "--run-dir",
                        str(base),
                        "--device",
                        args.device,
                        "--iterations",
                        str(args.iterations),
                        "--warmup-iterations",
                        str(args.warmup_iterations),
                    ]
                print(f"Running {base}", flush=True)
                with base.with_suffix(".log").open("w", encoding="utf8") as log:
                    rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=False).returncode
                if rc:
                    print(f"Failed, see {base}.log", file=sys.stderr)
                    return rc
                report = yaml.safe_load(path.read_text(encoding="utf8"))
                results.append({"mode": mode, "repeat": repeat, **report})
                (args.output / "summary.json").write_text(
                    json.dumps(results, indent=2, allow_nan=False), encoding="utf8"
                )
                print(f"{n} {mode} {report['slot_transitions_per_wall_second']:.1f} transitions/s", flush=True)
    return 0
