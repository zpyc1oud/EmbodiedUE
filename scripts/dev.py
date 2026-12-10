"""Unified repository developer and CI CLI for EmbodiedUE.

Keeps contributor/agent tooling strictly separate from the user-facing ``uerl``
product CLI while providing one discoverable, lazy-loaded entry point over
``scripts/*.py``.
"""

from __future__ import annotations

import importlib
import sys
from collections.abc import Callable
from pathlib import Path
from typing import cast

_EntryFn = Callable[[list[str] | None], int]

_ROUTES: dict[str, dict[str, tuple[str, str]]] = {
    "check": {
        "boundaries": ("scripts.check_arch_boundaries", "Run static architectural boundary gates."),
        "slop": ("scripts.check_slop", "Run ratcheted Python/C++ anti-slop quality gates."),
        "docs": ("scripts.check_docs", "Verify documentation links, CLI references, and native skills."),
        "static": ("scripts.run_all_tests", "Run the full CI-equivalent static gate suite (--static-only)."),
        "feature-map": ("scripts.generate_feature_map", "Verify docs/feature-map.yaml matches the codebase."),
        "state-chart": ("scripts.generate_state_chart", "Verify docs/session-state-chart.md matches session code."),
    },
    "test": {
        "all": ("scripts.run_all_tests", "Run full or sharded Python + UE Automation + E2E suites."),
        "e2e": ("scripts.run_e2e", "Run targeted or sharded UE E2E test suites."),
        "impacted": ("scripts.select_impacted_tests", "Select minimal L0/L1/L2 tests from git diff."),
    },
    "evidence": {
        "render": ("scripts.generate_pr_evidence", "Render deterministic PR validation Markdown from summary.yaml."),
        "contact-sheet": ("scripts.make_contact_sheet", "Assemble a labeled PNG contact sheet from a video."),
    },
    "build": {
        "worker": ("scripts.build_headless_worker", "Build the headless UE training worker binary."),
        "plugin": ("scripts.package_plugin", "Package the standalone UERLEngine plugin archive."),
    },
    "bench": {
        "runtime": ("scripts.benchmark_runtime", "Run the manual UE runtime throughput benchmark."),
    },
}


def _print_root_help() -> None:
    print("usage: python scripts/dev.py <group> <command> [args...]")
    print("\nUnified EmbodiedUE developer & CI tooling CLI:\n")
    for group, subcommands in _ROUTES.items():
        names = ", ".join(subcommands)
        print(f"  {group:<10} {names}")
    print("\nRun 'python scripts/dev.py <group> --help' for subcommand descriptions.")


def _print_group_help(group: str) -> None:
    print(f"usage: python scripts/dev.py {group} <command> [args...]\n")
    for name, (_, desc) in _ROUTES[group].items():
        print(f"  {name:<12} {desc}")


def _dispatch(module_name: str, argv: list[str]) -> int:
    repo_root = str(Path(__file__).resolve().parents[1])
    if repo_root not in sys.path:
        sys.path.insert(0, repo_root)
    module = importlib.import_module(module_name)
    entry = cast(_EntryFn, module.main)
    return int(entry(argv))


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if not args or args[0] in {"-h", "--help"}:
        _print_root_help()
        return 0

    group = args[0]
    if group not in _ROUTES:
        print(f"Unknown dev command group: {group!r}. Available: {', '.join(_ROUTES)}", file=sys.stderr)
        return 2

    rest = args[1:]
    if not rest or rest[0] in {"-h", "--help"}:
        _print_group_help(group)
        return 0

    subcommand = rest[0]
    subcommands = _ROUTES[group]
    if subcommand not in subcommands:
        print(
            f"Unknown '{group}' subcommand: {subcommand!r}. Available: {', '.join(subcommands)}",
            file=sys.stderr,
        )
        return 2

    module_name, _ = subcommands[subcommand]
    passthrough = ["--static-only", *rest[1:]] if (group, subcommand) == ("check", "static") else rest[1:]
    return _dispatch(module_name, passthrough)


if __name__ == "__main__":
    raise SystemExit(main())
