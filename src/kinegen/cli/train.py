"""Train one registered Task through the generic UE-RL PPO workflow."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import TYPE_CHECKING

from .boundary import guard, parse_overrides
from .flags import TRAIN_FLAGS, add_common_flags, add_host_flags, apply_common_flags, build_host_launch_overrides

if TYPE_CHECKING:
    from ..application.continuation import Continuation
    from ..core.config import ResolvedRunConfig
    from ..training.checkpoint import ResumeState


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Train one registered UE-RL Task with RSL-RL PPO.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Examples:\n"
            "  kinegen train --task cartpole --num-envs 64 --max-iterations 200\n"
            "  kinegen train --task cartpole --resume latest --max-iterations 400\n"
            "  kinegen train --task cartpole --presentation viewport --num-envs 4\n\n"
            "Additional typed config overrides use repeated --<dotted-path> <value> entries."
        ),
    )

    training = parser.add_argument_group("Training")
    training.add_argument("--task", required=True, help="Registered Task ID.")
    add_common_flags(training, TRAIN_FLAGS)
    training.add_argument(
        "--terrain-level",
        type=int,
        help="Fix every training Slot to this zero-based terrain level and disable terrain curriculum.",
    )
    training.add_argument(
        "--num-workers",
        type=int,
        default=1,
        help="Number of parallel UE Worker processes to split Slots across (default: 1).",
    )

    run_group = parser.add_argument_group("Run & continuation")
    run_group.add_argument(
        "--run-dir",
        type=Path,
        help="Output directory for this Run; defaults to a new task-scoped timestamped directory.",
    )
    run_group.add_argument(
        "--resume",
        help=(
            "Continue from a checkpoint with its complete Run configuration, a Run directory, or 'latest'. "
            "A Run uses model_final.pt, or the highest rsl_rl/model_<iteration>.pt "
            "when training stopped before the final file was written."
        ),
    )
    run_group.add_argument(
        "--run-name",
        help="Readable name used in the default Run directory.",
    )

    host_group = parser.add_argument_group("UE host & display")
    add_host_flags(host_group)
    host_group.add_argument(
        "--map",
        dest="map_name",
        help="UE World long package name; continuation preserves the recorded map.",
    )
    host_group.add_argument(
        "--presentation",
        choices=("none", "viewport", "gameplay"),
        default="none",
        help="Worker presentation: 'none' launches headless; 'viewport' opens a UE5 window.",
    )
    host_group.add_argument("--res-x", type=int, default=640, help="Viewport width in pixels (viewport only).")
    host_group.add_argument("--res-y", type=int, default=360, help="Viewport height in pixels (viewport only).")

    debug_group = parser.add_argument_group("Debugging")
    debug_group.add_argument(
        "--debug-trace", type=Path, help="Stream every Slot's control-step and PPO evidence to a new YAML file."
    )
    debug_group.add_argument(
        "--debug-rollouts",
        type=int,
        default=2,
        help="Capture this many initial full rollouts (default: 2). Does not stop training.",
    )
    return parser


def _report_continuation_and_resume(
    continuation: Continuation | None,
    resume_state: ResumeState | None,
    config: ResolvedRunConfig,
    direct_overrides: dict[str, str],
    launch_overrides: dict[str, str],
    *,
    generated_output: bool,
) -> None:
    if continuation is not None:
        continuation.validate_output(config.logging.run_directory)
        print(f"[RUN] config={continuation.source.source_path} intent=continuation")
        report_overrides = dict(direct_overrides)
        if generated_output:
            del report_overrides["logging.run_directory"]
        for change in continuation.changes(config, report_overrides, launch_overrides):
            print(
                f"[CONFIG] {change.path}: {json.dumps(change.saved)} -> {json.dumps(change.effective)} "
                f"source={change.source}"
            )
    if resume_state is not None:
        random_text = "restore" if resume_state.restores_decimation_rng else "not_recorded_fixed_interval"
        print(
            f"[RESTORE] actor=restore critic=restore optimizer=restore iteration={resume_state.iteration} "
            f"normalization={'frozen' if resume_state.options.freeze_observation_normalization else 'update'} "
            f"curriculum={','.join(resume_state.curriculum_terms) or 'none'} "
            f"decimation_rng={random_text} "
            f"terrain_level={resume_state.options.terrain_level} options_source={resume_state.options_source} "
            "episodes=fresh full_rng=not_saved physics_state=not_saved"
        )


@guard
def main(argv: list[str] | None = None) -> int:
    parser = _parser()
    args, remaining = parser.parse_known_args(argv)

    from ..application.continuation import Continuation
    from ..application.run_config import load_run_config_source
    from ..errors import ConfigError
    from ..training import (
        make_run_directory,
        record_command,
        resolve_resume_checkpoint,
        run_training,
    )
    from ..training.checkpoint import inspect_resume_checkpoint
    from ..training.configuration import resolve_training_algorithm
    from ..training.export_contract import EXPORT_CONTRACT_FILENAME
    from ..training.runs import best_checkpoint

    if args.debug_rollouts < 1:
        parser.error("--debug-rollouts must be positive")
    if args.num_workers < 1:
        parser.error("--num-workers must be positive")
    direct_overrides = apply_common_flags(parser, args, parse_overrides(parser, remaining), TRAIN_FLAGS)
    if args.run_dir is not None and "logging.run_directory" in direct_overrides:
        parser.error("--run-dir cannot be combined with --logging.run_directory")
    if args.resume is not None and "runner.checkpoint" in direct_overrides:
        parser.error("--resume cannot be combined with --runner.checkpoint")
    reference = args.resume or direct_overrides.get("runner.checkpoint")
    continuation = (
        Continuation.open(args.task, resolve_resume_checkpoint(reference, task_id=args.task))
        if reference is not None
        else None
    )
    if args.map_name:
        direct_overrides["session.map_path"] = args.map_name
    source = continuation.source if continuation is not None else load_run_config_source(args.task, None)
    base_config = (
        continuation.resolve(direct_overrides) if continuation is not None else source.resolve(direct_overrides).config
    )
    algorithm = resolve_training_algorithm(base_config, debug_enabled=args.debug_trace is not None)
    resume_state = (
        None if continuation is None else inspect_resume_checkpoint(base_config, terrain_level=args.terrain_level)
    )
    map_name = base_config.session.map_path
    launch_overrides = build_host_launch_overrides(args, direct_overrides, map_name)
    generated_output = False
    if args.run_dir is not None:
        direct_overrides["logging.run_directory"] = str(args.run_dir)
    elif "logging.run_directory" not in direct_overrides:
        generated_output = True
        configured_name = base_config.runner.parameters.get("run_name", "run")
        run_directory = make_run_directory(args.task, run_name=args.run_name or str(configured_name))
        direct_overrides["logging.run_directory"] = str(run_directory)
    overrides = {**launch_overrides, **direct_overrides, "session.map_path": map_name}
    config = (
        continuation.resolve(direct_overrides, launch_overrides=launch_overrides)
        if continuation is not None
        else source.resolve(overrides).config
    )
    _report_continuation_and_resume(
        continuation,
        resume_state,
        config,
        direct_overrides,
        launch_overrides,
        generated_output=generated_output,
    )
    directory = config.logging.run_directory
    if continuation is None and (
        (directory / EXPORT_CONTRACT_FILENAME).exists() or best_checkpoint(directory) is not None
    ):
        raise ConfigError(
            "previous training output exists; choose a new --run-dir, optionally with --resume",
            code="TRAINING_OUTPUT_CONFLICT",
            path="logging.run_directory",
        )
    record_command(directory, list(sys.argv[1:] if argv is None else argv))
    resume_text = f" resume={config.runner.checkpoint}" if config.runner.checkpoint is not None else " resume=none"
    print(f"[RUN] directory={config.logging.run_directory}{resume_text}")
    print(
        f"[ALGORITHM] configured={algorithm.configured} effective={algorithm.effective} "
        f"objective={algorithm.objective} reference_dt_s={algorithm.reference_dt_s}"
    )
    debug_options = (
        {}
        if args.debug_trace is None
        else {"debug_trace_path": args.debug_trace, "debug_rollouts": args.debug_rollouts}
    )
    worker_options = {} if args.num_workers == 1 else {"num_workers": args.num_workers}
    if resume_state is None:
        result = run_training(config, terrain_level=args.terrain_level, **debug_options, **worker_options)
    else:
        result = run_training(
            config,
            terrain_level=resume_state.options.terrain_level,
            freeze_observation_normalization=resume_state.options.freeze_observation_normalization,
            **debug_options,
            **worker_options,
        )
    print(
        f"[VERIFY] VC-007: task={result.task_id} iterations={result.iterations} "
        f"checkpoint={result.checkpoint} metrics={result.metrics_directory} "
        f"config_hash={result.normalized_hash} shutdown=PASS"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
