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
        "boundaries": ("scripts.checks.check_arch_boundaries", "Run strict architectural boundary checks."),
        "docs": ("scripts.checks.check_docs", "Verify documentation links and CLI references."),
        "protocol": ("scripts.checks.generate_protocol", "Verify generated Python/C++ protocol files match schema."),
        "static": ("scripts.testing.run_all_tests:static_main", "Run CI checks and the non-UE Python test suite."),
    },
    "gen": {
        "protocol": ("scripts.checks.generate_protocol", "Regenerate Python and C++ protocol files from JSON schema."),
    },
    "test": {
        "all": ("scripts.testing.run_all_tests", "Run full or sharded Python + UE Automation + E2E suites."),
        "e2e": ("scripts.testing.run_e2e", "Run targeted or sharded UE E2E test suites."),
        "impacted": ("scripts.testing.select_impacted_tests", "Select PR verification routing from git diff."),
    },
    "evidence": {
        "render": (
            "scripts.reports.generate_pr_evidence",
            "Render deterministic PR validation Markdown from summary.yaml.",
        ),
        "contact-sheet": ("scripts.reports.make_contact_sheet", "Assemble a labeled PNG contact sheet from a video."),
    },
    "build": {
        "editor": ("scripts.build_tools.build_editor", "Build the UERLHostEditor Win64 Development target."),
        "worker": ("scripts.build_tools.build_headless_worker", "Build the headless UE training worker binary."),
        "plugin": ("scripts.build_tools.package_plugin", "Package the standalone UERLEngine plugin archive."),
    },
    "bench": {
        "sweep": ("scripts.reports.benchmark_sweep", "Run independent environment counts and compare JSON results."),
        "train": ("scripts.reports.benchmark_train", "Profile PPO training and process memory."),
        "runtime": ("scripts.reports.benchmark_runtime", "Run the manual UE runtime throughput benchmark."),
    },
    "import": {
        "robot": (
            "scripts.import_tools.import_isaac_robot",
            "Import an Isaac Lab USD articulation as native UE 5.8 assets.",
        ),
    },
}

_DEFAULT_FLAGS: dict[tuple[str, str], tuple[str, ...]] = {
    ("check", "boundaries"): ("--strict",),
    ("check", "protocol"): ("--check",),
}


def _print_root_help() -> None:
    print("usage: python scripts/dev.py <group> <command> [args...]")
    print("       python scripts/dev.py init [--ue-root PATH]")
    print("       python scripts/dev.py fix")
    print("\nUnified KineGen developer & CI tooling CLI:\n")
    for group, subcommands in _ROUTES.items():
        names = ", ".join(subcommands)
        print(f"  {group:<10} {names}")
    print(f"  {'init':<10} Detect, validate, and write local .kinegen.toml host config.")
    print(f"  {'fix':<10} Format, auto-fix lint, and regenerate protocol.")
    print("\nRun 'python scripts/dev.py <group> --help' for subcommand descriptions.")


def _print_group_help(group: str) -> None:
    print(f"usage: python scripts/dev.py {group} <command> [args...]\n")
    for name, (_, desc) in _ROUTES[group].items():
        print(f"  {name:<12} {desc}")


def _dispatch(target: str, argv: list[str]) -> int:
    for path in (_REPO_ROOT, _REPO_ROOT / "src"):
        if str(path) not in sys.path:
            sys.path.insert(0, str(path))
    module_name, _, entry_name = target.partition(":")
    module = importlib.import_module(module_name)
    entry = cast(_EntryFn, getattr(module, entry_name or "main"))
    try:
        return int(entry(argv))
    except SystemExit as exc:
        if exc.code in (None, 0):
            return 0
        raise


def _run_fix_step(label: str, cmd: list[str]) -> int:
    print(f"[dev fix] {label}: {' '.join(cmd)}")
    return subprocess.run(cmd, cwd=_REPO_ROOT, check=False).returncode


def _run_fix(argv: list[str]) -> int:
    if any(arg in {"-h", "--help"} for arg in argv):
        print("usage: python scripts/dev.py fix")
        print("\nRun ruff format, ruff check --fix, and protocol codegen.")
        return 0
    if argv:
        print(f"Unknown fix argument(s): {', '.join(argv)}", file=sys.stderr)
        return 2
    steps: list[tuple[str, list[str]]] = [
        ("ruff format", [sys.executable, "-m", "ruff", "format"]),
        ("ruff check --fix", [sys.executable, "-m", "ruff", "check", "--fix"]),
        ("protocol codegen", [sys.executable, "scripts/dev.py", "gen", "protocol"]),
    ]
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
    if group == "init":
        return _dispatch("kinegen.cli.init", args[1:])
    if group == "fix":
        return _run_fix(args[1:])

    all_groups = (*_ROUTES, "init", "fix")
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

    target, _ = subcommands[subcommand]
    forwarded = rest[1:]
    defaults = _DEFAULT_FLAGS.get((group, subcommand), ())
    prefix = [flag for flag in defaults if flag not in forwarded]
    return _dispatch(target, [*prefix, *forwarded])


if __name__ == "__main__":
    raise SystemExit(main())
