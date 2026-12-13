"""Map everyday training flags onto the typed config paths they set."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
from pathlib import Path

from ..host import HostProfile, resolve_host_profile

_FLAG_PATHS = {
    "num_envs": "worker.slot_count",
    "seed": "worker.run_seed",
    "device": "runner.device",
    "max_iterations": "runner.max_iterations",
}
_FLAG_HELP = {
    "num_envs": "Parallel Slot count (worker.slot_count).",
    "seed": "Run seed (worker.run_seed).",
    "device": "Policy device, for example cuda:0 or cpu (runner.device).",
    "max_iterations": "Training iterations (runner.max_iterations).",
}
TRAIN_FLAGS = ("num_envs", "seed", "device", "max_iterations")
PLAY_FLAGS = ("seed", "device")
EXPORT_FLAGS = ("device",)


def add_common_flags(parser: argparse._ActionsContainer, names: tuple[str, ...]) -> None:
    """Add the everyday flags selected by one command."""

    for name in names:
        flag = f"--{name.replace('_', '-')}"
        if name == "device":
            parser.add_argument(flag, dest=name, help=_FLAG_HELP[name])
        else:
            parser.add_argument(flag, dest=name, type=int, help=_FLAG_HELP[name])


def apply_common_flags(
    parser: argparse.ArgumentParser,
    args: argparse.Namespace,
    overrides: dict[str, str],
    names: tuple[str, ...],
) -> dict[str, str]:
    """Copy set flags into overrides, rejecting a dotted path for the same field."""

    merged = dict(overrides)
    parsed = vars(args)
    for name in names:
        value = parsed[name]
        if value is None:
            continue
        path = _FLAG_PATHS[name]
        flag = f"--{name.replace('_', '-')}"
        if path in merged:
            parser.error(f"{flag} cannot be combined with --{path}")
        merged[path] = str(value)
    return merged


def add_host_flags(parser: argparse._ActionsContainer) -> None:
    """Add machine profile flags shared across host checks and runtime commands."""
    parser.add_argument("--host-profile", type=Path, help="TOML profile; else UERL_HOST_PROFILE or ~/.uerl/host.toml.")
    parser.add_argument("--ue-executable", type=Path, help="Override the profile's UnrealEditor-Cmd.exe path.")
    parser.add_argument("--project", type=Path, help="Override the profile's host .uproject path.")


def resolve_host_flags(args: argparse.Namespace) -> HostProfile:
    """Resolve machine paths only when the caller needs a local host."""
    return resolve_host_profile(
        profile_path=args.host_profile,
        ue_executable=args.ue_executable,
        project=args.project,
    )


def build_host_launch_overrides(
    args: argparse.Namespace,
    direct_overrides: dict[str, str],
    map_name: str,
    *,
    extra_worker_args: Sequence[str] = (),
) -> dict[str, str]:
    """Build UE Worker launch overrides unless attaching to a running session."""
    if direct_overrides.get("session.mode") == "attach":
        return {}
    from ..core.config import PresentationMode
    from ..core.config.snapshot import decode_worker_args, encode_worker_args
    from ..host.launch import build_launch_overrides

    host = resolve_host_flags(args)
    launch_overrides = build_launch_overrides(
        ue_executable=host.ue_executable,
        project=host.project,
        map_name=map_name,
        presentation=PresentationMode(args.presentation),
        window_size=(args.res_x, args.res_y),
    )
    explicit_port = direct_overrides.get("session.port")
    if explicit_port is not None or extra_worker_args:
        worker_args = decode_worker_args(launch_overrides["session.worker_args"])
        if explicit_port is not None:
            worker_args = [
                f"-uerlport={explicit_port}" if item.startswith("-uerlport=") else item for item in worker_args
            ]
        if extra_worker_args:
            worker_args.extend(extra_worker_args)
        launch_overrides["session.worker_args"] = encode_worker_args(worker_args)
    return launch_overrides


__all__ = [
    "EXPORT_FLAGS",
    "PLAY_FLAGS",
    "TRAIN_FLAGS",
    "add_common_flags",
    "add_host_flags",
    "apply_common_flags",
    "build_host_launch_overrides",
    "resolve_host_flags",
]
