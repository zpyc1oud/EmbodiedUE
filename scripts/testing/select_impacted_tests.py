from __future__ import annotations

import argparse
import concurrent.futures
import json
import subprocess
import sys
import tempfile
from collections.abc import Collection
from dataclasses import asdict, dataclass
from pathlib import Path, PurePosixPath, PureWindowsPath

from scripts.testing.run_e2e import PYTEST_TARGETS, expand_e2e_targets

REPO_ROOT = Path(__file__).resolve().parents[2]
_PYTHON_SUITES = ("tests/python/unit", "tests/python/integration")
_NON_UE_ROOTS = (*_PYTHON_SUITES, "tests/protocol", "tests/parity", "tests/tooling")
_PROTOCOL_TARGETS = (
    "tests/protocol",
    "tests/tooling/test_protocol_codegen.py",
    "tests/python/unit/test_transport_protocol_contract.py",
    "tests/python/integration/test_session.py",
    "tests/python/integration/test_bridge_session.py",
)


@dataclass(frozen=True, slots=True)
class ImpactedTestPlan:
    changed_files: tuple[str, ...]
    pytest_targets: tuple[str, ...]
    run_ue_automation: bool
    run_e2e_smoke: bool
    e2e_targets: tuple[str, ...]
    run_docs_check: bool
    run_boundary_check: bool


def _repo_path(value: str) -> str:
    path = PurePosixPath(value.replace("\\", "/"))
    if not value.strip() or not path.parts or path.is_absolute() or PureWindowsPath(path).drive or ".." in path.parts:
        raise ValueError(f"expected a repository-relative path: {value}")
    return path.as_posix()


def _local_test_targets(path: str, *, deleted: bool) -> set[str]:
    if PurePosixPath(path).match("test_*.py"):
        if not deleted:
            return {path}
        for suite in _PYTHON_SUITES:
            if path.startswith(suite + "/"):
                return {suite}
    if path.startswith("tests/python/"):
        targets = set(_PYTHON_SUITES)
        if path in {"tests/python/builders.py", "tests/python/unit/robot_shape_fixtures.py"}:
            targets.add("tests/parity/test_phantomx_observation_plan.py")
        return targets
    if path.startswith("tests/protocol/"):
        return set(_PROTOCOL_TARGETS)
    if path.startswith("tests/parity/"):
        targets = {"tests/parity"}
        if path.startswith(("tests/parity/cases/inputs/", "tests/parity/cases/controller/")):
            targets.update({"tests/python/unit/test_input_persistence.py", "tests/python/integration/test_session.py"})
        elif path.startswith("tests/parity/cases/artifact/"):
            targets.update({"tests/python/unit/test_policy_artifact.py", "tests/tooling/test_deploy_into_project.py"})
        elif path.startswith("tests/parity/cases/phantomx_variants/"):
            targets.add("tests/python/unit/test_phantomx_walk.py")
        return targets
    if path.startswith("tests/tooling/"):
        return {"tests/tooling"}
    return set(_NON_UE_ROOTS)


def plan_impacted_tests(changed_files: list[str], *, deleted: Collection[str] = ()) -> ImpactedTestPlan:

    normalized = tuple(sorted({_repo_path(p) for p in changed_files}))
    removed = {_repo_path(p) for p in deleted}
    pytest_targets: set[str] = set()
    run_ue_automation = False
    run_e2e_smoke = False
    e2e_targets: set[str] = set()
    run_docs_check = False
    run_boundary_check = False

    for path in normalized:
        is_doc = path.endswith(".md") or path.startswith("docs/")
        if is_doc:
            run_docs_check = True
        if path.startswith("scripts/") or path in {
            "pyproject.toml",
            ".github/workflows/static-checks.yml",
            ".github/workflows/ue-windows-checks.yml",
            ".github/workflows/ue-windows-release.yml",
        }:
            run_boundary_check = True
            pytest_targets.add("tests/tooling")
            if path in {"scripts/dev.py", "scripts/checks/check_docs.py"}:
                run_docs_check = True
            if path in {
                "scripts/dev.py",
                "scripts/testing/run_all_tests.py",
                "scripts/testing/run_e2e.py",
                "scripts/testing/select_impacted_tests.py",
                "scripts/testing/test_runner_support.py",
                ".github/workflows/ue-windows-checks.yml",
            }:
                run_ue_automation = True
            if path in {"scripts/dev.py", "scripts/testing/run_e2e.py", "scripts/testing/test_runner_support.py"}:
                run_e2e_smoke = True
        elif path.startswith("src/kinegen/core/codec/") or path == "protocol/bridge_protocol.json":
            run_boundary_check = True
            run_ue_automation = True
            run_e2e_smoke = True
            pytest_targets.update(_PROTOCOL_TARGETS)
        elif path.startswith("src/kinegen/cli/"):
            run_docs_check = True
            run_boundary_check = True
            pytest_targets.update({"tests/python/unit/test_cli_main.py", "tests/tooling/test_import_isolation.py"})
            pytest_targets.update(_PYTHON_SUITES)
            if path == "src/kinegen/cli/export.py":
                pytest_targets.add("tests/parity")
        elif path.startswith("src/kinegen/core/mdp/"):
            run_boundary_check = True
            run_ue_automation = True
            pytest_targets.add("tests/parity")
            pytest_targets.update(_PYTHON_SUITES)
        elif path.startswith("src/kinegen/policy/"):
            run_boundary_check = True
            run_ue_automation = True
            pytest_targets.add("tests/python/unit/test_policy_artifact.py")
            pytest_targets.add("tests/parity")
        elif path.startswith("src/kinegen/"):
            run_boundary_check = True
            pytest_targets.update(_PYTHON_SUITES)
            if path.startswith("src/kinegen/training/"):
                pytest_targets.add("tests/parity")
            if path.startswith("src/kinegen/runtime/session/"):
                pytest_targets.add("tests/protocol")
        elif path == "tests/terrain.py":
            pytest_targets.update(
                {
                    "tests/python/unit/test_resume_state.py",
                    "tests/python/unit/test_training_runner.py",
                    "tests/tooling/test_test_runner_paths.py",
                }
            )
            run_e2e_smoke = True
            e2e_targets.update(
                {
                    "tests/e2e/test_event_manager.py",
                    "tests/e2e/test_phantomx_worker.py",
                    "tests/e2e/test_terrain_curriculum.py",
                }
            )
        elif path.startswith("tests/protocol/support/"):
            pytest_targets.update(_PROTOCOL_TARGETS)
            run_e2e_smoke = True
            e2e_targets.add("tests/e2e/test_cartpole_worker.py")
        elif path.startswith("tests/e2e/"):
            run_ue_automation = True
            run_e2e_smoke = True
            if path in {
                "tests/e2e/support/physical_oracles.py",
                "tests/e2e/support/physical_probe.py",
                "tests/e2e/test_phantomx_physical_response.py",
            }:
                e2e_targets.add("tests/e2e/test_phantomx_physical_response.py")
                pytest_targets.update(
                    {"tests/python/unit/test_physical_oracles.py", "tests/tooling/test_physical_probe_config.py"}
                )
            elif PurePosixPath(path).match("test_*.py"):
                e2e_targets.add(path)
                if path in {
                    "tests/e2e/test_phantomx_worker.py",
                    "tests/e2e/test_event_manager.py",
                    "tests/e2e/test_terrain_curriculum.py",
                    "tests/e2e/test_phantomx_walk_export.py",
                }:
                    pytest_targets.add("tests/tooling/test_test_runner_paths.py")
            elif path in {"tests/e2e/support/phase1.py", "tests/e2e/support/socket_negative.py"}:
                e2e_targets.add("tests/e2e/test_cartpole_worker.py")
                pytest_targets.add("tests/tooling")
            elif path.startswith("tests/e2e/support/") or path == "tests/e2e/conftest.py":
                e2e_targets.update(expand_e2e_targets("all"))
                pytest_targets.update({"tests/tooling", "tests/python/unit/test_physical_oracles.py"})
        elif path.startswith("tests/") and not is_doc:
            pytest_targets.update(_local_test_targets(path, deleted=path in removed))
        elif path.startswith(
            (
                "engine/Plugins/UERLTraining/Source/UERLWorker/",
                "engine/Plugins/UERLTraining/Source/UERLTransport/",
            )
        ):
            run_ue_automation = True
            run_e2e_smoke = True
            run_boundary_check = True
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")
        elif path.startswith("engine/"):
            run_ue_automation = True
            run_boundary_check = True
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")
        elif not is_doc:
            pytest_targets.update(_NON_UE_ROOTS)

    pytest_targets.difference_update(removed)
    if run_e2e_smoke:
        e2e_targets.update(PYTEST_TARGETS["smoke"])
    e2e_targets.difference_update(removed)
    return ImpactedTestPlan(
        changed_files=normalized,
        pytest_targets=tuple(sorted(pytest_targets)),
        run_ue_automation=run_ue_automation,
        run_e2e_smoke=run_e2e_smoke,
        e2e_targets=tuple(sorted(e2e_targets)),
        run_docs_check=run_docs_check,
        run_boundary_check=run_boundary_check,
    )


def _git_changed_files(repo_root: Path, base: str) -> tuple[list[str], set[str]]:
    command = ["git", "diff", "--no-renames", "--name-status", "-z"]
    try:
        out = subprocess.check_output(
            [*command, f"{base}...HEAD"], cwd=repo_root, stderr=subprocess.DEVNULL, encoding="utf-8"
        )
    except subprocess.CalledProcessError:
        out = subprocess.check_output([*command, base, "HEAD"], cwd=repo_root, encoding="utf-8")
    fields = out.split("\0")[:-1]
    paths = fields[1::2]
    return paths, {path for status, path in zip(fields[::2], paths, strict=True) if status == "D"}


def _working_tree_changed_files(repo_root: Path) -> tuple[list[str], set[str]]:
    out = subprocess.check_output(
        ["git", "status", "--porcelain=v1", "-z", "--untracked-files=all"],
        cwd=repo_root,
        encoding="utf-8",
    )
    entries = out.split("\0")
    paths: list[str] = []
    deleted: set[str] = set()
    idx = 0
    while idx < len(entries):
        entry = entries[idx]
        idx += 1
        if len(entry) < 4:
            continue
        xy = entry[:2]
        path = entry[3:]
        paths.append(path)
        if xy[1] == "D" or (xy[0] == "D" and xy[1] == " "):
            deleted.add(path)
        if xy[0] in {"R", "C"} or xy[1] in {"R", "C"}:
            if idx < len(entries) and entries[idx]:
                old_path = entries[idx]
                paths.append(old_path)
                if "R" in xy:
                    deleted.add(old_path)
            idx += 1
    return paths, deleted


def _run_impacted_pytest(targets: tuple[str, ...], *, jobs: int, json_mode: bool) -> int:
    if jobs <= 1:
        result = subprocess.run(
            [
                sys.executable,
                "-m",
                "pytest",
                "-q",
                "--strict-markers",
                "--strict-config",
                "-o",
                "addopts=",
                *targets,
            ],
            cwd=REPO_ROOT,
            stdout=sys.stderr if json_mode else None,
        )
        return result.returncode

    from scripts.testing.run_all_tests import _python_shard_command, discover_python_shards

    shards = discover_python_shards(jobs, targets)
    if len(shards) <= 1:
        return _run_impacted_pytest(targets, jobs=1, json_mode=json_mode)

    with tempfile.TemporaryDirectory(prefix="kinegen-impacted-") as temp_root:
        commands = [
            _python_shard_command(shard, basetemp=Path(temp_root) / f"shard-{idx + 1}")
            for idx, shard in enumerate(shards)
        ]
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(commands)) as executor:
            futures = [
                executor.submit(
                    subprocess.run,
                    command,
                    cwd=REPO_ROOT,
                    stdout=sys.stderr if json_mode else None,
                )
                for command in commands
            ]
            for future in futures:
                rc = future.result().returncode
                if rc != 0:
                    return rc
    return 0


def main(argv: list[str] | None = None) -> int:
    from scripts.testing.test_runner_support import positive_int

    parser = argparse.ArgumentParser(
        prog="python scripts/dev.py test impacted",
        description="Print a plan without running tests. Example: %(prog)s --base origin/main --json",
    )
    parser.add_argument("--base", default="main", help="Compare committed changes to this ref (default: main).")
    parser.add_argument(
        "-w",
        "--working-tree",
        action="store_true",
        help="Include staged, unstaged, and untracked working-tree changes alongside --base...HEAD.",
    )
    parser.add_argument(
        "--files", action="extend", nargs="+", help="Changed paths, including uncommitted files, instead of Git diff."
    )
    parser.add_argument(
        "--json", action="store_true", help="Print only the JSON plan to stdout; test logs go to stderr."
    )
    parser.add_argument(
        "--execute", action="store_true", help="Run non-UE pytest only; exit 2 for pending UE or no Python tests."
    )
    parser.add_argument(
        "-j",
        "--jobs",
        type=positive_int,
        default=1,
        help="Run impacted Python tests across N parallel shards when --execute is set (default: 1).",
    )
    args = parser.parse_args(argv)

    if args.working_tree and args.files is not None:
        parser.error("--working-tree cannot be combined with --files")

    deleted: set[str]
    if args.files is not None:
        changed, deleted = args.files, set()
    else:
        changed, deleted = _git_changed_files(REPO_ROOT, args.base)
        if args.working_tree:
            wt_changed, wt_deleted = _working_tree_changed_files(REPO_ROOT)
            changed = [*changed, *wt_changed]
            deleted = {path for path in (deleted | wt_deleted) if not (REPO_ROOT / path).exists()}
    try:
        plan = plan_impacted_tests(changed, deleted=deleted)
    except ValueError as error:
        parser.error(str(error))
    if args.execute and args.files is not None:
        for path in plan.changed_files:
            if not (REPO_ROOT / path).is_file():
                parser.error(f"Input file not found: {path}")
    if args.execute and plan.pytest_targets:
        from scripts.testing.test_runner_support import reject_collection_only

        reject_collection_only(parser)

    if args.json:
        print(json.dumps(asdict(plan), indent=2))
    else:
        print(f"Changed files: {len(plan.changed_files)}")
        print(
            f"  boundary_check: {plan.run_boundary_check} | docs_check: {plan.run_docs_check} | "
            f"ue_automation: {plan.run_ue_automation} | e2e_smoke: {plan.run_e2e_smoke}"
        )
        if plan.e2e_targets:
            print(f"  e2e: {' '.join(plan.e2e_targets)}")
        if plan.pytest_targets:
            print(f"  pytest: {' '.join(plan.pytest_targets)}")

    if not args.execute:
        return 0
    if plan.pytest_targets:
        rc = _run_impacted_pytest(plan.pytest_targets, jobs=args.jobs, json_mode=args.json)
        if rc:
            return rc
    if plan.run_ue_automation or plan.run_e2e_smoke:
        print("UE checks not run by --execute. Pending on a configured Windows host:", file=sys.stderr)
        if plan.run_ue_automation:
            print("  python scripts/dev.py test all --ue-automation-only", file=sys.stderr)
        if plan.e2e_targets:
            print("  python scripts/dev.py test e2e --files", *plan.e2e_targets, file=sys.stderr)
        return 2
    if not plan.pytest_targets:
        print("No Python tests selected; no tests run.", file=sys.stderr)
        return 2
    return 0
