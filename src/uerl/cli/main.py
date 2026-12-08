"""Dispatch the discoverable ``uerl <command>`` command family."""

from __future__ import annotations

import argparse
import importlib
import sys
from collections.abc import Callable
from typing import cast

CommandEntry = Callable[[list[str] | None], int]

_COMMAND_NAMES: tuple[str, ...] = (
    "check",
    "config",
    "deploy",
    "diagnose",
    "export",
    "new",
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


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="uerl",
        description="Discoverable UE-RL training, playback, export, and inspection commands.",
    )
    parser.add_argument("command", choices=tuple(_COMMANDS), help="Command to run.")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if not args or args[0] in {"-h", "--help"}:
        _parser().print_help()
        return 0
    command = args.pop(0)
    if command not in _COMMANDS:
        parser = _parser()
        parser.error(f"unknown command: {command}")
    return _COMMANDS[command](args)


if __name__ == "__main__":
    raise SystemExit(main())
