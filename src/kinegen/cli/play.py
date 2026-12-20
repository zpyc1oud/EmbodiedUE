"""Play and evaluate one registered UE-RL checkpoint."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Protocol, cast, runtime_checkable

from ..core.config.canonical import canonical_json
from ..core.config.manifest import capture_git_identity
from ..presentation import InternalViewportRecorder
from .boundary import guard, parse_overrides, validate_saved_run_overrides
from .flags import PLAY_FLAGS, add_common_flags, add_host_flags, apply_common_flags, build_host_launch_overrides

__all__ = ["InternalViewportRecorder", "_parser", "main"]


@runtime_checkable
class _HasTerminationEvents(Protocol):
    @property
    def termination_events(self) -> object: ...


def _write_record_evidence(
    recorder: InternalViewportRecorder,
    result: object,
    *,
    terrain_level: int | None,
) -> Path:
    evidence_path = recorder.output.with_suffix(".json")
    termination_events = result.termination_events if isinstance(result, _HasTerminationEvents) else ()
    payload = {
        "evaluation": result,
        "git_identity": capture_git_identity(),
        "record": {
            "capture": "ue-internal",
            "fps": recorder.fps,
            "frames": recorder.frame_count,
            "recording": "PASS",
            "resolution": recorder.size,
            "terrain_level": terrain_level,
            "termination_events": termination_events,
            "video": recorder.output,
        },
    }
    evidence_path.write_text(canonical_json(payload) + "\n", encoding="utf-8")
    return evidence_path


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Run a trained UE-RL policy deterministically.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Examples:\n"
            "  kinegen play --task cartpole --run latest\n"
            "  kinegen play --checkpoint runs/cartpole/model_final.pt --steps 300 --presentation none\n"
            "  kinegen play --task go2_flat --run latest --record walk.mp4 --record-seconds 10"
        ),
    )

    target_group = parser.add_argument_group("Target & evaluation")
    target_group.add_argument(
        "--task",
        help="Optional with a Run snapshot; required for 'latest' and must match the saved Task ID.",
    )
    target_group.add_argument(
        "--checkpoint",
        type=Path,
        help="RSL-RL checkpoint; its saved Run config may be embedded or found in an ancestor Run.",
    )
    target_group.add_argument(
        "--run",
        help=(
            "Run directory or 'latest'. Uses model_final.pt, else the highest rsl_rl/model_<iteration>.pt, "
            "and saved Run config for Task identity and trained settings. 'latest' requires --task."
        ),
    )
    add_common_flags(target_group, PLAY_FLAGS)
    target_group.add_argument("--steps", type=int, default=500, help="Fixed evaluation horizon.")
    target_group.add_argument(
        "--terrain-level",
        type=int,
        help="Fix the terrain level for playback; omit to use the task curriculum.",
    )

    target_group.add_argument(
        "--terrain-column", type=int, help="Select the zero-based column of an authored terrain atlas."
    )
    host_group = parser.add_argument_group("UE host & display")
    add_host_flags(host_group)
    host_group.add_argument(
        "--map",
        dest="map_name",
        help="UE World long package name; defaults to the recorded Run map, then the registered Task map.",
    )
    host_group.add_argument(
        "--presentation",
        choices=("none", "viewport", "gameplay"),
        default="viewport",
        help="Use gameplay to preserve the map's playable Pawn; viewport installs the KineGen observer.",
    )
    host_group.add_argument("--res-x", type=int, default=1280, help="Viewport width in pixels (default: 1280).")
    host_group.add_argument("--res-y", type=int, default=720, help="Viewport height in pixels (default: 720).")

    control_group = parser.add_argument_group("Controller & recording")
    control_group.add_argument(
        "--controller",
        default="task",
        help=(
            "Play command publisher. 'task' keeps task sampling; 'player' reads keys; "
            "'fixed' publishes the explicit --fixed-velocity on every step and reset."
        ),
    )
    control_group.add_argument(
        "--fixed-velocity",
        help="Three comma-separated values for the fixed velocity controller, for example 0.45,0,0.",
    )
    control_group.add_argument(
        "--record",
        type=Path,
        help="Encode frames captured from the UE renderer into this MP4 path.",
    )
    control_group.add_argument("--record-seconds", type=float, default=20.0, help="Maximum recorded duration.")
    control_group.add_argument("--record-fps", type=int, default=30, help="Encoded video frame rate.")
    control_group.add_argument(
        "--trace",
        type=Path,
        help="Write paired Task/UE step evidence as YAML; requires Task export plans.",
    )
    return parser


def _resolve_play_target(
    parser: argparse.ArgumentParser,
    args: argparse.Namespace,
) -> tuple[Path, Path | None]:
    from ..application.run_config import find_run_directory_for_checkpoint
    from ..training import resolve_resume_checkpoint, resolve_run_directory

    if args.run is not None and args.checkpoint is not None:
        parser.error("--run cannot be combined with --checkpoint")
    if args.run is None and args.checkpoint is None:
        parser.error("one of --run or --checkpoint is required")
    if args.run == "latest" and args.task is None:
        parser.error("--task is required with --run latest because latest is selected within a Task")
    if args.run is None:
        checkpoint = args.checkpoint
        assert checkpoint is not None
        run_directory = find_run_directory_for_checkpoint(checkpoint)
    else:
        run_directory = resolve_run_directory(args.run, task_id=args.task)
        checkpoint = resolve_resume_checkpoint(run_directory, task_id=args.task)
    if not checkpoint.is_file():
        parser.error(f"checkpoint not found: {checkpoint}")
    return checkpoint, run_directory


def _parse_play_controller(
    parser: argparse.ArgumentParser,
    args: argparse.Namespace,
) -> tuple[float, float, float] | None:
    from ..tasks.controllers import known_play_controllers

    if args.controller not in known_play_controllers():
        parser.error(f"unknown play controller {args.controller!r}")
    if args.controller != "fixed":
        if args.fixed_velocity is not None:
            parser.error("--fixed-velocity requires --controller fixed")
        return None
    if args.fixed_velocity is None:
        parser.error("--controller fixed requires --fixed-velocity FORWARD,LATERAL,YAW_RATE")
    try:
        fixed_values = tuple(float(value.strip()) for value in args.fixed_velocity.split(","))
    except ValueError:
        parser.error("--fixed-velocity must contain three comma-separated numbers")
    if len(fixed_values) != 3:
        parser.error("--fixed-velocity must contain exactly three comma-separated numbers")
    return (fixed_values[0], fixed_values[1], fixed_values[2])


def _start_viewport_recorder(
    parser: argparse.ArgumentParser,
    args: argparse.Namespace,
    direct_overrides: dict[str, str],
) -> InternalViewportRecorder | None:
    if args.record is None:
        return None
    if args.presentation != "viewport":
        parser.error("--record requires --presentation viewport")
    if direct_overrides.get("session.mode") == "attach":
        parser.error("--record requires play to launch a new viewport")
    if args.record_seconds <= 0.0:
        parser.error("--record-seconds must be positive")
    if args.record_fps < 1:
        parser.error("--record-fps must be positive")
    if args.res_x < 1 or args.res_y < 1:
        parser.error("--res-x and --res-y must be positive")
    recorder = InternalViewportRecorder(
        args.record,
        fps=args.record_fps,
        seconds=args.record_seconds,
        size=(args.res_x, args.res_y),
    )
    recorder.start()
    return recorder


@guard
def main(argv: list[str] | None = None) -> int:
    from ..application.run_config import load_run_config_source
    from ..tasks.evaluation import EvaluationSummary, format_generic_evaluation
    from ..tasks.registry import create_default_registry
    from ..training import run_evaluation

    parser = _parser()
    args, remaining = parser.parse_known_args(argv)
    checkpoint, run_directory = _resolve_play_target(parser, args)
    print(f"[RUN] checkpoint={checkpoint}")
    direct_overrides = apply_common_flags(parser, args, parse_overrides(parser, remaining), PLAY_FLAGS)
    direct_overrides.setdefault("worker.slot_count", "1")
    fixed_velocity = _parse_play_controller(parser, args)
    if args.map_name:
        direct_overrides["session.map_path"] = args.map_name
    validate_saved_run_overrides(parser, direct_overrides, operation="play")
    run_config_source = load_run_config_source(args.task, run_directory, strict=True, checkpoint=checkpoint)
    base_config = run_config_source.resolve(direct_overrides).config
    if base_config.worker.slot_count != 1:
        parser.error("play controls one robot")
    if args.terrain_column is not None:
        from ..core.config.atlas import AtlasRoutes

        atlas = AtlasRoutes.from_worker(base_config.worker)
        if atlas is None or "atlas_column" not in base_config.worker.environment_config:
            parser.error("--terrain-column requires an authored terrain atlas")
        if not 0 <= args.terrain_column < atlas.width:
            parser.error("--terrain-column is outside the authored atlas")
        direct_overrides["worker.environment_config.atlas_column"] = str(args.terrain_column)
    map_name = base_config.session.map_path
    recorder = _start_viewport_recorder(parser, args, direct_overrides)

    try:
        launch_overrides = build_host_launch_overrides(
            args,
            direct_overrides,
            map_name,
            extra_worker_args=recorder.worker_arguments() if recorder is not None else (),
        )
        resolved = run_config_source.resolve({**launch_overrides, **direct_overrides, "session.map_path": map_name})
        config = resolved.config
        print(f"[RUN] config={resolved.source_path or 'task defaults'}")
    except BaseException:
        if recorder is not None:
            recorder.abort()
        raise

    try:
        result = run_evaluation(
            config,
            checkpoint=checkpoint,
            steps=args.steps,
            terrain_level=args.terrain_level,
            restore_curriculum=False,
            play_controller=args.controller,
            fixed_velocity=fixed_velocity,
            trace_path=args.trace,
        )
    except BaseException:
        if recorder is not None:
            recorder.stop(raise_on_error=False)
        raise

    record_evidence: Path | None = None
    if recorder is not None:
        recorder.stop()
        record_evidence = _write_record_evidence(recorder, result, terrain_level=args.terrain_level)
    summary = cast(EvaluationSummary, result)
    formatted = create_default_registry().format_evaluation(summary.task_id, result)
    line = formatted or format_generic_evaluation(summary)
    terrain_text = f"terrain_level={args.terrain_level if args.terrain_level is not None else 'auto'}"
    print(line.replace("shutdown=PASS", f"{terrain_text} shutdown=PASS"))
    if recorder is not None:
        print(
            f"[VERIFY] video={recorder.output} bytes={recorder.output.stat().st_size} "
            f"frames={recorder.frame_count} capture=ue-internal recording=PASS"
        )
        print(f"[VERIFY] record_metadata={record_evidence} persistence=PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
