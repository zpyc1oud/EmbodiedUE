"""Dispatch the discoverable ``kinegen <command>`` command family."""

from __future__ import annotations

import difflib
import importlib
import importlib.metadata
import sys
from collections.abc import Callable
from typing import cast

CommandEntry = Callable[[list[str] | None], int]

_COMMAND_GROUPS: tuple[tuple[str, tuple[tuple[str, str], ...]], ...] = (
    (
        "Core workflow",
        (
            ("train", "Train a registered Task with RSL-RL PPO."),
            ("play", "Evaluate or record a trained checkpoint in UE."),
            ("export", "Export a trained checkpoint to a standalone UE Policy artifact."),
            ("deploy", "Install and verify an exported Policy artifact in a UE project."),
        ),
    ),
    (
        "Inspect & troubleshoot",
        (
            ("init", "Detect, validate, and write the local UE 5.8 host config."),
            ("tasks", "List registered Tasks and their default environments."),
            ("runs", "List local training Runs and latest checkpoints."),
            ("config", "Inspect resolved Task and Run configuration."),
            ("check", "Verify local UE host, plugin, and runtime readiness."),
            ("diagnose", "Audit recorded training or playback trace files."),
        ),
    ),
)

_COMMAND_NAMES: tuple[str, ...] = (
    "check",
    "config",
    "deploy",
    "diagnose",
    "export",
    "init",
    "play",
    "runs",
    "tasks",
    "train",
)


def _make_lazy_command(name: str) -> CommandEntry:
    def _run(argv: list[str] | None = None) -> int:
        module = importlib.import_module(f"{__package__}.{name}")
        entry = cast(CommandEntry, module.main)
        return entry(argv)

    return _run


_COMMANDS: dict[str, CommandEntry] = {name: _make_lazy_command(name) for name in _COMMAND_NAMES}


def _package_version() -> str:
    for dist_name in ("kinegen", "embodied-ue", "kinegen"):
        try:
            return importlib.metadata.version(dist_name)
        except importlib.metadata.PackageNotFoundError:
            continue
    return "0.0.0-dev"


def _format_root_help() -> str:
    lines = [
        "usage: kinegen [-h] [-V] <command> [args...]",
        "",
        "Discoverable UE-RL training, playback, export, and inspection commands.",
        "",
    ]
    for group_title, items in _COMMAND_GROUPS:
        lines.append(f"{group_title}:")
        for name, description in items:
            lines.append(f"  {name:<10} {description}")
        lines.append("")
    lines.extend(
        [
            "Options:",
            "  -h, --help     Show this help message and exit.",
            "  -V, --version  Show the installed kinegen version and exit.",
            "",
            "Run 'kinegen <command> --help' for command-specific flags and examples.",
        ]
    )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if not args or args[0] in {"-h", "--help"}:
        print(_format_root_help())
        return 0
    if args[0] in {"-V", "--version"}:
        print(f"kinegen {_package_version()}")
        return 0
    command = args.pop(0)
    if command not in _COMMANDS:
        matches = difflib.get_close_matches(command, _COMMAND_NAMES, n=1, cutoff=0.6)
        hint = f" Did you mean '{matches[0]}'?" if matches else ""
        print(
            f"kinegen: error: unknown command '{command}'.{hint}\nAvailable commands: {', '.join(_COMMAND_NAMES)}",
            file=sys.stderr,
        )
        raise SystemExit(2)
    return _COMMANDS[command](args)


if __name__ == "__main__":
    raise SystemExit(main())
