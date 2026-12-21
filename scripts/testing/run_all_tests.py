from __future__ import annotations

import argparse
import os
import re
import sys
import tempfile
from collections.abc import Sequence
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

_PYTHON_WEIGHT_HINTS: dict[str, int] = {
    "test_dev_cli.py": 250_000,
    "test_import_isolation.py": 220_000,
    "test_test_runner_execution.py": 220_000,
    "test_test_runner_paths.py": 180_000,
    "test_arch_boundaries.py": 150_000,
    "test_phantomx_walk.py": 160_000,
    "test_rsl_rl_curriculum_checkpoint.py": 150_000,
    "test_terrain_curriculum.py": 140_000,
    "test_stage_profiler.py": 140_000,
    "test_robot_observation.py": 140_000,
    "test_policy_export.py": 130_000,
}

PYTHON_TEST_ROOTS: tuple[str, ...] = (
    "tests/python/unit",
    "tests/python/integration",
    "tests/protocol/unit",
    "tests/protocol/integration",
    "tests/tooling",
    "tests/parity",
)

UE_AUTOMATION_GROUPS: tuple[tuple[str, str], ...] = (
    (
        "unit and core policy/worker integration",
        "UERL.Unit+"
        "UERL.Integration.Policy+"
        "UERL.Integration.Worker.SlotCollision+"
        "UERL.Integration.Worker.SharedWorldCollision",
    ),
    (
        "robot, environment-pool, and terrain integration",
        "UERL.Integration.Robot+UERL.Integration.Worker.EnvironmentPool+UERL.Integration.Worker.Terrain",
    ),
    (
        "quantitative physics response",
        "UERL.Integration.PhysicsResponse",
    ),
)

E2E_AUTOMATION_CASES = {
    "UERL.Harness.Worker.PIEAttach",
    "UERL.E2E.Policy.FreshExport",
}


def selected_automation_cases() -> tuple[tuple[str, ...], ...]:
    from scripts.checks.check_arch_boundaries import _strip_cpp_comments_preserving_lines

    sources = (
        REPO_ROOT / "engine/Plugins/UERLEngine/Source",
        REPO_ROOT / "engine/Plugins/UERLTraining/Source",
    )
    pattern = re.compile(r'IMPLEMENT_\w+_AUTOMATION_TEST\s*\(\s*\w+\s*(?:,\s*\w+\s*)?,\s*"([^"]+)"')
    names = [
        name
        for source in sources
        for path in source.rglob("*.cpp")
        for name in pattern.findall(_strip_cpp_comments_preserving_lines(path.read_text(encoding="utf-8-sig")))
    ]
    if not names or len(set(names)) != len(names):
        raise ValueError("native Automation registrations are empty or duplicated")
    selected = tuple(
        tuple(sorted(name for name in names if any(part in name for part in filters.split("+"))))
        for _, filters in UE_AUTOMATION_GROUPS
    )
    for name in names:
        owners = sum(name in group for group in selected) + int(name in E2E_AUTOMATION_CASES)
        if owners != 1:
            raise ValueError(f"Automation case must have exactly one execution owner: {name}")
    if not all(selected) or not E2E_AUTOMATION_CASES.issubset(names):
        raise ValueError("Automation execution group or E2E registration is missing")
    return selected


PHYSICS_RESPONSE_CASES: tuple[str, ...] = selected_automation_cases()[2]


def _default_python_jobs() -> int:
    return min(6, max(1, (os.cpu_count() or 1) // 2))


def _shard_basetemp(run_dir: Path, label: str) -> Path:
    root = Path(tempfile.gettempdir()) / "kinegen-pytest"
    root.mkdir(parents=True, exist_ok=True)
    return root / f"{run_dir.name}-{label}"


def _python_shard_command(
    shard: Sequence[str],
    *,
    basetemp: Path,
    keyword: str | None = None,
) -> list[str]:
    command = [
        sys.executable,
        "-m",
        "pytest",
        "-p",
        "no:cacheprovider",
        f"--basetemp={basetemp}",
        "-q",
        "--strict-markers",
        "--strict-config",
        "-o",
        "addopts=",
    ]
    if keyword:
        command.extend(["-k", keyword])
    command.extend(shard)
    return command


def _weight_for_path(path: Path) -> int:
    try:
        size_weight = max(1, path.stat().st_size)
    except OSError:
        size_weight = 1
    return _PYTHON_WEIGHT_HINTS.get(path.name, size_weight)


def _expand_python_targets(targets: Sequence[str] | None) -> list[tuple[int, str]]:
    roots = targets if targets else PYTHON_TEST_ROOTS
    seen: set[str] = set()
    files: list[tuple[int, str]] = []
    for target in roots:
        if "::" in target:
            if target not in seen:
                seen.add(target)
                file_part = target.split("::", 1)[0]
                files.append((_weight_for_path(REPO_ROOT / file_part), target))
            continue
        candidate = REPO_ROOT / target
        if candidate.is_dir():
            for child in sorted(candidate.rglob("test_*.py")):
                rel = child.relative_to(REPO_ROOT).as_posix()
                if rel not in seen:
                    seen.add(rel)
                    files.append((_weight_for_path(child), rel))
        elif candidate.is_file():
            rel = candidate.relative_to(REPO_ROOT).as_posix() if candidate.is_relative_to(REPO_ROOT) else target
            if rel not in seen:
                seen.add(rel)
                files.append((_weight_for_path(candidate), rel))
        elif targets and target not in seen:
            seen.add(target)
            files.append((1, target))
    return files


def discover_python_shards(jobs: int, targets: Sequence[str] | None = None) -> list[list[str]]:
    if jobs <= 1:
        return [list(targets)] if targets else [[]]
    files = _expand_python_targets(targets)
    if len(files) <= 1:
        return [[path for _, path in files]]

    shard_count = min(jobs, len(files))
    buckets: list[list[str]] = [[] for _ in range(shard_count)]
    loads = [0] * shard_count
    for weight, path in sorted(files, key=lambda item: (-item[0], item[1])):
        target_idx = min(range(shard_count), key=lambda idx: (loads[idx], len(buckets[idx]), idx))
        buckets[target_idx].append(path)
        loads[target_idx] += weight
    return [sorted(bucket) for bucket in buckets if bucket]


def _resolve_jobs(args: argparse.Namespace) -> tuple[int, int, int]:
    default_py = _default_python_jobs() if args.fast else 1
    default_auto = 1
    default_e2e = 2 if args.fast else 1
    return (
        args.python_jobs if args.python_jobs is not None else default_py,
        args.automation_jobs if args.automation_jobs is not None else default_auto,
        args.e2e_jobs if args.e2e_jobs is not None else default_e2e,
    )


def static_only_commands(python_executable: str = sys.executable) -> list[tuple[str, list[str]]]:
    return [
        ("Arch Boundaries", [python_executable, "scripts/dev.py", "check", "boundaries"]),
        ("Docs", [python_executable, "scripts/dev.py", "check", "docs"]),
        ("Protocol Codegen", [python_executable, "scripts/dev.py", "check", "protocol"]),
        ("Ruff", [python_executable, "-m", "ruff", "check"]),
        ("Ruff format", [python_executable, "-m", "ruff", "format", "--check"]),
        ("Mypy", [python_executable, "-m", "mypy"]),
        ("Python", [python_executable, "-m", "pytest", "-q", "--strict-markers", "--strict-config", "-o", "addopts="]),
    ]


def py_main(argv: list[str] | None = None) -> int:
    from scripts.testing.test_runner_support import TestRun, add_report_flags, positive_int, reject_collection_only

    parser = argparse.ArgumentParser(
        prog="python scripts/dev.py test py",
        description="Run non-UE Python pytest suites with automatic parallel sharding. No UE host required.",
    )
    parser.add_argument(
        "targets",
        nargs="*",
        help="Optional test files, directories, or pytest node IDs (default: all non-UE suites).",
    )
    parser.add_argument(
        "-k",
        "--keyword",
        default=None,
        help="Only run tests matching the given pytest -k substring expression.",
    )
    parser.add_argument(
        "-j",
        "--jobs",
        type=positive_int,
        default=None,
        help="Run pytest across N parallel shards (default: auto up to 6).",
    )
    add_report_flags(parser)
    args = parser.parse_args(argv)
    reject_collection_only(parser)

    jobs = args.jobs if args.jobs is not None else _default_python_jobs()
    py_shards = discover_python_shards(jobs, args.targets or None)
    py_names = (
        ["Python"] if len(py_shards) <= 1 else [f"Python [{idx + 1}/{len(py_shards)}]" for idx in range(len(py_shards))]
    )
    run = TestRun(
        args.output_dir,
        py_names,
        args.timeout,
        show_progress=not args.no_progress,
    )
    if len(py_shards) <= 1:
        command = [
            sys.executable,
            "-m",
            "pytest",
            "-q",
            "--strict-markers",
            "--strict-config",
            "-o",
            "addopts=",
        ]
        if args.keyword:
            command.extend(["-k", args.keyword])
        if py_shards:
            command.extend(py_shards[0])
        return run.run(0, command)

    py_tasks = [
        (
            idx,
            _python_shard_command(
                shard,
                basetemp=_shard_basetemp(run.directory, f"py-{idx + 1}"),
                keyword=args.keyword,
            ),
        )
        for idx, shard in enumerate(py_shards)
    ]
    return run.run_parallel(py_tasks, max_workers=len(py_shards), stagger_s=0.0)


def static_main(argv: list[str] | None = None) -> int:
    from scripts.testing.test_runner_support import TestRun, add_report_flags, positive_int, reject_collection_only

    parser = argparse.ArgumentParser(
        prog="python scripts/dev.py check static",
        description="Run boundaries, docs, protocol, Ruff, formatting, Mypy and non-UE pytest. No UE host required.",
    )
    parser.add_argument(
        "--python-jobs",
        type=positive_int,
        default=None,
        help="Run non-UE pytest across N parallel shards (default: auto up to 6).",
    )
    add_report_flags(parser)
    tokens = sys.argv[1:] if argv is None else argv
    if "-h" not in tokens and "--help" not in tokens and "--ue-automation-only" in tokens:
        parser.error("For UE Automation use: python scripts/dev.py test all --ue-automation-only")
    args = parser.parse_args(argv)
    reject_collection_only(parser)
    stages = static_only_commands(sys.executable)
    prefix_stages = stages[:-1]
    python_stage = stages[-1]
    python_jobs = args.python_jobs if args.python_jobs is not None else _default_python_jobs()
    py_shards = discover_python_shards(python_jobs)
    py_names = (
        [python_stage[0]]
        if len(py_shards) <= 1
        else [f"Python [{idx + 1}/{len(py_shards)}]" for idx in range(len(py_shards))]
    )
    run = TestRun(
        args.output_dir,
        [*(name for name, _ in prefix_stages), *py_names],
        args.timeout,
        show_progress=not args.no_progress,
    )
    for idx, (_, command) in enumerate(prefix_stages):
        status = run.run(idx, command)
        if status:
            return status
    py_start = len(prefix_stages)
    if len(py_shards) <= 1:
        return run.run(py_start, python_stage[1])
    py_tasks = [
        (
            py_start + idx,
            _python_shard_command(
                shard,
                basetemp=_shard_basetemp(run.directory, f"py-{idx + 1}"),
            ),
        )
        for idx, shard in enumerate(py_shards)
    ]
    return run.run_parallel(py_tasks, max_workers=len(py_shards), stagger_s=0.0)


def _build_auto_commands(
    run: object,
    auto_start: int,
    auto_groups: Sequence[tuple[str, str, tuple[str, ...]]],
) -> list[tuple[int, list[str], Path, tuple[str, ...]]]:
    from scripts.testing.test_runner_support import TestRun

    assert isinstance(run, TestRun)
    assert run.host is not None
    auto_commands: list[tuple[int, list[str], Path, tuple[str, ...]]] = []
    for offset, (_, filters, expected_names) in enumerate(auto_groups):
        stage_index = auto_start + offset
        log = run.directory / f"{stage_index + 1:02d}.ue.log"
        command = [
            str(run.host.ue_executable),
            str(run.host.project),
            "/Engine/Maps/Entry",
            f"-ExecCmds=Automation RunTests {filters};Quit",
            f"-abslog={log}",
            "-unattended",
            "-nullrhi",
            "-nosound",
            "-NoSplash",
            "-notraceserver",
            "-trace=none",
            "-traceautostart=false",
        ]
        run.set_stage_progress(
            stage_index,
            total=len(expected_names),
            log_path=log,
            kind="automation",
        )
        auto_commands.append((stage_index, command, log, expected_names))
    return auto_commands


def _verify_auto_results(
    run: object,
    auto_commands: Sequence[tuple[int, list[str], Path, tuple[str, ...]]],
) -> int:
    from scripts.testing.test_runner_support import TestRun

    assert isinstance(run, TestRun)
    check_failed = False
    for stage_index, _, log, expected_names in auto_commands:
        stage = run.stages[stage_index]
        if stage.status == "failed" and log.is_file():
            for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
                if "Result={Fail" in line or "LogAutomationController: Error:" in line:
                    print(line, flush=True)
        if stage.status in {"passed", "failed"} and run.check_automation(
            stage_index,
            log,
            len(expected_names),
            required_names=expected_names,
        ):
            check_failed = True
    return 1 if check_failed else 0


def main(argv: list[str] | None = None) -> int:
    from scripts.testing.run_e2e import plan_e2e_shards, pytest_command, pytest_shard_command
    from scripts.testing.test_runner_support import TestRun, add_runner_flags, positive_int, reject_collection_only

    parser = argparse.ArgumentParser(
        prog="python scripts/dev.py test all",
        usage="%(prog)s [--fast | --ue-automation-only] [options]",
        description="Run Python, UE Automation and E2E. Example: %(prog)s --fast --timeout 2400",
    )
    parser.add_argument(
        "--fast",
        action="store_true",
        help="Run Python shards alongside combined UE Automation, and split E2E into two shards.",
    )
    parser.add_argument(
        "--ue-automation-only",
        action="store_true",
        help="Run native Unit and Integration groups only, verifying case names.",
    )
    parser.add_argument(
        "--filter",
        action="append",
        default=None,
        metavar="SUBSTRING",
        help="Filter UE Automation cases by substring (repeatable; requires --ue-automation-only).",
    )
    jobs = parser.add_argument_group("Advanced: parallelism")
    jobs.add_argument(
        "--python-jobs",
        type=positive_int,
        default=None,
        help="Run non-UE pytest across N parallel shards (default: 1, or auto up to 6 with --fast).",
    )
    jobs.add_argument(
        "--automation-jobs",
        type=positive_int,
        default=None,
        help="Run UE Automation across N Editor processes (default: 1 combined launch).",
    )
    jobs.add_argument(
        "--e2e-jobs",
        type=positive_int,
        default=None,
        help="Run UE E2E test files across N parallel worker shards (default: 1, or 2 with --fast).",
    )
    add_runner_flags(parser)
    tokens = sys.argv[1:] if argv is None else argv
    if "-h" not in tokens and "--help" not in tokens and "--static-only" in tokens:
        parser.error("For static checks use: python scripts/dev.py check static")
    args = parser.parse_args(argv)
    if args.filter and not args.ue_automation_only:
        parser.error("--filter requires --ue-automation-only")
    if args.filter and any(not item.strip() for item in args.filter):
        parser.error("--filter value must be non-empty")
    if args.ue_automation_only and (args.fast or args.python_jobs or args.e2e_jobs):
        parser.error("--ue-automation-only does not run Python or E2E; omit --fast, --python-jobs and --e2e-jobs")
    if not args.ue_automation_only:
        reject_collection_only(parser)
    python_jobs, automation_jobs, e2e_jobs = _resolve_jobs(args)
    required_cases = selected_automation_cases()
    if args.filter:
        all_cases = tuple(sorted(name for group in required_cases for name in group))
        matched = tuple(name for name in all_cases if any(item in name for item in args.filter))
        if not matched:
            parser.error(f"No UE Automation cases matched --filter: {', '.join(args.filter)}")
        auto_groups: tuple[tuple[str, str, tuple[str, ...]], ...] = (
            ("UE Automation (filtered)", "+".join(matched), matched),
        )
    elif automation_jobs <= 1:
        combined_filters = "+".join(filters for _, filters in UE_AUTOMATION_GROUPS)
        combined_names = tuple(sorted(name for group in required_cases for name in group))
        auto_groups = (("UE Automation", combined_filters, combined_names),)
    else:
        auto_groups = tuple(
            (label, filters, required_cases[idx]) for idx, (label, filters) in enumerate(UE_AUTOMATION_GROUPS)
        )

    py_shards = [] if args.ue_automation_only else discover_python_shards(python_jobs)
    e2e_shards = [] if args.ue_automation_only else plan_e2e_shards("all", e2e_jobs)

    py_names = (
        []
        if args.ue_automation_only
        else (
            ["Python"]
            if len(py_shards) <= 1
            else [f"Python [{idx + 1}/{len(py_shards)}]" for idx in range(len(py_shards))]
        )
    )
    auto_names = [label for label, _, _ in auto_groups]
    e2e_names = (
        []
        if args.ue_automation_only
        else (
            ["UE E2E"]
            if len(e2e_shards) <= 1
            else [f"UE E2E [{idx + 1}/{len(e2e_shards)}]" for idx in range(len(e2e_shards))]
        )
    )
    names = [*py_names, *auto_names, *e2e_names]

    run = TestRun(
        args.output_dir,
        names,
        args.timeout,
        show_progress=not args.no_progress,
    )

    py_tasks: list[tuple[int, list[str]]] = []
    if not args.ue_automation_only:
        if len(py_shards) <= 1:
            py_tasks = [
                (0, [sys.executable, "-m", "pytest", "-q", "--strict-markers", "--strict-config", "-o", "addopts="])
            ]
        else:
            py_tasks = [
                (
                    idx,
                    _python_shard_command(
                        shard,
                        basetemp=_shard_basetemp(run.directory, f"py-{idx + 1}"),
                    ),
                )
                for idx, shard in enumerate(py_shards)
            ]

    auto_start = len(py_names)
    overlap_python_and_auto = not args.ue_automation_only and args.fast and automation_jobs <= 1
    if overlap_python_and_auto:
        if not run.configure_host(args, auto_start):
            return 2
        auto_commands = _build_auto_commands(run, auto_start, auto_groups)
        combined_tasks = [*py_tasks, *((stage_index, command) for stage_index, command, _, _ in auto_commands)]
        status = run.run_parallel(combined_tasks, max_workers=len(combined_tasks), stagger_s=0.0)
        check_status = _verify_auto_results(run, auto_commands)
        if status:
            return status
        if check_status:
            return check_status
    else:
        if not args.ue_automation_only:
            if len(py_tasks) == 1:
                status = run.run(py_tasks[0][0], py_tasks[0][1])
            else:
                status = run.run_parallel(py_tasks, max_workers=len(py_tasks), stagger_s=0.0)
            if status:
                return status

        if not run.configure_host(args, auto_start):
            return 2
        auto_commands = _build_auto_commands(run, auto_start, auto_groups)
        if automation_jobs <= 1 or len(auto_commands) == 1:
            for stage_index, command, _, _ in auto_commands:
                status = run.run(stage_index, command)
                check_status = _verify_auto_results(run, auto_commands)
                if status:
                    return status
                if check_status:
                    return check_status
        else:
            auto_tasks = [(stage_index, command) for stage_index, command, _, _ in auto_commands]
            status = run.run_parallel(
                auto_tasks,
                max_workers=min(automation_jobs, len(auto_tasks)),
                stagger_s=1.5,
            )
            check_status = _verify_auto_results(run, auto_commands)
            if status:
                return status
            if check_status:
                return check_status

    if args.ue_automation_only:
        return 0

    e2e_start = auto_start + len(auto_names)
    if len(e2e_shards) <= 1:
        return run.run(e2e_start, pytest_command("all"))
    e2e_tasks = [
        (
            e2e_start + idx,
            pytest_shard_command(
                shard,
                None,
                basetemp=_shard_basetemp(run.directory, f"e2e-{idx + 1}"),
            ),
        )
        for idx, shard in enumerate(e2e_shards)
    ]
    return run.run_parallel(e2e_tasks, max_workers=len(e2e_shards), stagger_s=2.0)
