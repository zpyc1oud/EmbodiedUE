"""Select the minimal verification routing impacted by changed repository paths.

Maps changed paths to Tier 1 Python targets and Tier 2 Windows PR routing flags
(UE Automation and Python-UE E2E smoke).
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from collections.abc import Collection
from dataclasses import asdict, dataclass
from pathlib import Path, PurePosixPath, PureWindowsPath

REPO_ROOT = Path(__file__).resolve().parents[1]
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
    """PR verification routing derived from changed repository paths."""

    changed_files: tuple[str, ...]
    pytest_targets: tuple[str, ...]
    run_ue_automation: bool
    run_e2e_smoke: bool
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
            targets.add("tests/parity/test_phantomx_109_plan.py")
        return targets
    if path.startswith("tests/protocol/"):
        return set(_PROTOCOL_TARGETS)
    if path.startswith("tests/parity/"):
        targets = {"tests/parity"}
        # Some corpora also exercise public APIs outside the parity suite.
        if path.startswith(("tests/parity/cases/inputs/", "tests/parity/cases/controller/")):
            targets.update({"tests/python/unit/test_input_persistence.py", "tests/python/integration/test_session.py"})
        elif path.startswith("tests/parity/cases/artifact/"):
            targets.update({"tests/python/unit/test_policy_artifact.py", "tests/tooling/test_deploy_into_project.py"})
        elif path.startswith("tests/parity/cases/phantomx_variants/"):
            targets.add("tests/python/unit/test_phantomx_walk.py")
        return targets
    if path.startswith("tests/tooling/"):
        return {"tests/tooling"}
    if path == "tests/terrain.py":
        return {"tests/python/unit/test_resume_state.py", "tests/python/unit/test_training_runner.py"}
    return set(_NON_UE_ROOTS)


def plan_impacted_tests(changed_files: list[str], *, deleted: Collection[str] = ()) -> ImpactedTestPlan:
    """Map repository-relative changed paths to a minimal verification routing plan."""

    normalized = tuple(sorted({_repo_path(p) for p in changed_files}))
    removed = {_repo_path(p) for p in deleted}
    pytest_targets: set[str] = set()
    run_ue_automation = False
    run_e2e_smoke = False
    run_docs_check = False
    run_boundary_check = False

    for path in normalized:
        is_doc = path.endswith(".md") or path.startswith(("docs/", ".agents/skills/"))
        if is_doc:
            run_docs_check = True
            if path == "docs/feature-map.yaml":
                pytest_targets.add("tests/tooling/test_feature_map.py")
            if path == "docs/session-state-chart.md":
                pytest_targets.add("tests/protocol/unit/test_session_state_machine.py")
        if path.startswith("scripts/") or path in {
            "pyproject.toml",
            ".github/workflows/static-checks.yml",
            ".github/workflows/ue-windows-checks.yml",
            ".github/workflows/ue-windows-release.yml",
        }:
            run_boundary_check = True
            pytest_targets.add("tests/tooling")
            if path in {
                "scripts/run_all_tests.py",
                "scripts/run_e2e.py",
                "scripts/select_impacted_tests.py",
                "scripts/test_runner_support.py",
                ".github/workflows/ue-windows-checks.yml",
            }:
                run_ue_automation = True
            if path in {"scripts/run_e2e.py", "scripts/test_runner_support.py"}:
                run_e2e_smoke = True
        elif path.startswith("src/uerl/core/codec/"):
            run_boundary_check = True
            run_ue_automation = True
            run_e2e_smoke = True
            pytest_targets.update(_PROTOCOL_TARGETS)
        elif path == "protocol/bridge_protocol.json":
            pytest_targets.update(_PROTOCOL_TARGETS)
        elif path.startswith("src/uerl/cli/"):
            run_docs_check = True
            run_boundary_check = True
            pytest_targets.update({"tests/python/unit/test_cli_main.py", "tests/tooling/test_import_isolation.py"})
            pytest_targets.update(_PYTHON_SUITES)
            if path == "src/uerl/cli/export.py":
                pytest_targets.add("tests/parity")
        elif path.startswith("src/uerl/core/mdp/"):
            run_boundary_check = True
            run_ue_automation = True
            pytest_targets.update(
                {"tests/parity", "tests/python/unit/test_plan_operators.py", "tests/python/unit/test_plan_executor.py"}
            )
        elif path.startswith("src/uerl/policy/"):
            run_boundary_check = True
            run_ue_automation = True
            pytest_targets.update({"tests/parity/test_artifact_parity.py", "tests/python/unit/test_policy_artifact.py"})
        elif path.startswith("src/uerl/"):
            run_boundary_check = True
            pytest_targets.update(_PYTHON_SUITES)
            if path.startswith("src/uerl/training/"):
                pytest_targets.add("tests/parity")
            if path.startswith("src/uerl/runtime/session/"):
                pytest_targets.add("tests/protocol")
        elif path.startswith("tests/e2e/"):
            run_ue_automation = True
            run_e2e_smoke = True
            if path in {"tests/e2e/support/physical_oracles.py", "tests/e2e/test_phantomx_physical_response.py"}:
                pytest_targets.update(
                    {"tests/python/unit/test_physical_oracles.py", "tests/tooling/test_physical_probe_config.py"}
                )
            elif path.startswith("tests/e2e/support/"):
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

    # Other changes in this diff can also select the removed file indirectly.
    pytest_targets.difference_update(removed)
    return ImpactedTestPlan(
        changed_files=normalized,
        pytest_targets=tuple(sorted(pytest_targets)),
        run_ue_automation=run_ue_automation,
        run_e2e_smoke=run_e2e_smoke,
        run_docs_check=run_docs_check,
        run_boundary_check=run_boundary_check,
    )


def _git_changed_files(repo_root: Path, base: str) -> tuple[list[str], set[str]]:
    # Report a rename as a deletion plus an addition so both suites are considered.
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


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="main", help="Git ref to diff against (default: main).")
    parser.add_argument("--files", nargs="+", default=None, help="Explicit list of changed files (overrides git diff).")
    parser.add_argument("--json", action="store_true", help="Emit the impacted test plan as JSON.")
    parser.add_argument("--execute", action="store_true", help="Run the selected Python pytest targets immediately.")
    args = parser.parse_args(argv)

    changed, deleted = _git_changed_files(REPO_ROOT, args.base) if args.files is None else (args.files, set())
    try:
        plan = plan_impacted_tests(changed, deleted=deleted)
    except ValueError as error:
        parser.error(str(error))
    if args.execute and args.files is not None:
        for path in plan.changed_files:
            if not (REPO_ROOT / path).is_file():
                parser.error(f"Input file not found: {path}")

    if args.json:
        print(json.dumps(asdict(plan), indent=2))
    else:
        print(f"Changed files: {len(plan.changed_files)}")
        print(
            f"  boundary_check: {plan.run_boundary_check} | docs_check: {plan.run_docs_check} | "
            f"ue_automation: {plan.run_ue_automation} | e2e_smoke: {plan.run_e2e_smoke}"
        )
        if plan.pytest_targets:
            print(f"  pytest: {' '.join(plan.pytest_targets)}")

    if args.execute and plan.pytest_targets:
        result = subprocess.run(
            [sys.executable, "-m", "pytest", "-q", "-o", "addopts=", *plan.pytest_targets], cwd=REPO_ROOT
        )
        return result.returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
