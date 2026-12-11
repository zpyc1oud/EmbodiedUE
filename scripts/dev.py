"""Unified repository developer and CI CLI for EmbodiedUE.

Keeps contributor/agent tooling strictly separate from the user-facing ``uerl``
product CLI while providing one discoverable, lazy-loaded entry point over
``scripts/*.py``.
"""

from __future__ import annotations

import difflib
import importlib
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path
from typing import cast

_EntryFn = Callable[[list[str] | None], int]
_REPO_ROOT = Path(__file__).resolve().parents[1]

_ROUTES: dict[str, dict[str, tuple[str, str]]] = {
    "check": {
        "boundaries": ("scripts.check_arch_boundaries", "Run static architectural boundary gates."),
        "slop": ("scripts.check_slop", "Run ratcheted Python/C++ anti-slop quality gates."),
        "docs": ("scripts.check_docs", "Verify documentation links, CLI references, and native skills."),
        "protocol": ("scripts.generate_protocol", "Verify generated Python/C++ protocol files match schema."),
        "policy-zoo": ("scripts.validate_policy_zoo", "Validate the Policy Zoo catalog."),
        "static": ("scripts.run_all_tests", "Run the full CI-equivalent static gate suite (--static-only)."),
        "feature-map": ("scripts.generate_feature_map", "Verify docs/feature-map.yaml matches the codebase."),
        "state-chart": ("scripts.generate_state_chart", "Verify docs/session-state-chart.md matches session code."),
    },
    "gen": {
        "protocol": ("scripts.generate_protocol", "Regenerate Python and C++ protocol files from JSON schema."),
    },
    "test": {
        "all": ("scripts.run_all_tests", "Run full or sharded Python + UE Automation + E2E suites."),
        "e2e": ("scripts.run_e2e", "Run targeted or sharded UE E2E test suites."),
        "impacted": ("scripts.select_impacted_tests", "Select PR verification routing from git diff."),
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

_DEFAULT_FLAGS: dict[tuple[str, str], tuple[str, ...]] = {
    ("check", "static"): ("--static-only",),
    ("check", "protocol"): ("--check",),
}


def _print_root_help() -> None:
    print("usage: python scripts/dev.py <group> <command> [args...]")
    print("       python scripts/dev.py fix [--tighten]")
    print("\nUnified EmbodiedUE developer & CI tooling CLI:\n")
    for group, subcommands in _ROUTES.items():
        names = ", ".join(subcommands)
        print(f"  {group:<10} {names}")
    print(f"  {'fix':<10} Format, auto-fix lint, regenerate protocol, and optionally tighten slop baseline.")
    print("\nRun 'python scripts/dev.py <group> --help' for subcommand descriptions.")


def _print_group_help(group: str) -> None:
    print(f"usage: python scripts/dev.py {group} <command> [args...]\n")
    for name, (_, desc) in _ROUTES[group].items():
        print(f"  {name:<12} {desc}")


def _dispatch(module_name: str, argv: list[str]) -> int:
    repo_root = str(_REPO_ROOT)
    if repo_root not in sys.path:
        sys.path.insert(0, repo_root)
    module = importlib.import_module(module_name)
    entry = cast(_EntryFn, module.main)
    return int(entry(argv))


def _run_fix_step(label: str, cmd: list[str]) -> int:
    print(f"[dev fix] {label}: {' '.join(cmd)}")
    return subprocess.run(cmd, cwd=_REPO_ROOT, check=False).returncode


def _run_fix(argv: list[str]) -> int:
    if any(arg in {"-h", "--help"} for arg in argv):
        print("usage: python scripts/dev.py fix [--tighten]")
        print("\nRun ruff format, ruff check --fix, protocol codegen, and optional slop baseline tightening.")
        return 0
    unknown = [arg for arg in argv if arg != "--tighten"]
    if unknown:
        print(f"Unknown fix argument(s): {', '.join(unknown)}. Supported: --tighten", file=sys.stderr)
        return 2
    steps: list[tuple[str, list[str]]] = [
        ("ruff format", [sys.executable, "-m", "ruff", "format"]),
        ("ruff check --fix", [sys.executable, "-m", "ruff", "check", "--fix"]),
        ("protocol codegen", [sys.executable, "scripts/generate_protocol.py"]),
    ]
    if "--tighten" in argv:
        steps.append(("tighten slop baseline", [sys.executable, "scripts/check_slop.py", "--tighten"]))
    for label, cmd in steps:
        rc = _run_fix_step(label, cmd)
        if rc != 0:
            return rc
    return 0


def _suggest(value: str, candidates: tuple[str, ...]) -> str:
    matches = difflib.get_close_matches(value, candidates, n=1, cutoff=0.6)
    return f" Did you mean '{matches[0]}'?" if matches else ""


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if not args or args[0] in {"-h", "--help"}:
        _print_root_help()
        return 0

    group = args[0]
    if group == "fix":
        return _run_fix(args[1:])

    all_groups = (*_ROUTES, "fix")
    if group not in _ROUTES:
        hint = _suggest(group, all_groups)
        print(f"Unknown dev command group: {group!r}.{hint} Available: {', '.join(all_groups)}", file=sys.stderr)
        return 2

    rest = args[1:]
    if not rest or rest[0] in {"-h", "--help"}:
        _print_group_help(group)
        return 0

    subcommand = rest[0]
    subcommands = _ROUTES[group]
    if subcommand not in subcommands:
        hint = _suggest(subcommand, tuple(subcommands))
        print(
            f"Unknown '{group}' subcommand: {subcommand!r}.{hint} Available: {', '.join(subcommands)}",
            file=sys.stderr,
        )
        return 2

    module_name, _ = subcommands[subcommand]
    prefix = _DEFAULT_FLAGS.get((group, subcommand), ())
    return _dispatch(module_name, [*prefix, *rest[1:]])


if __name__ == "__main__":
    raise SystemExit(main())
