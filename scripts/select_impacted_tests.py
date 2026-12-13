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
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]


@dataclass(frozen=True, slots=True)
class ImpactedTestPlan:
    """PR verification routing derived from changed repository paths."""

    changed_files: tuple[str, ...]
    pytest_targets: tuple[str, ...]
    run_ue_automation: bool
    run_e2e_smoke: bool
    run_docs_check: bool
    run_boundary_check: bool


def plan_impacted_tests(changed_files: list[str], *, deleted: Collection[str] = ()) -> ImpactedTestPlan:
    """Map repository-relative changed paths to a minimal verification routing plan."""

    normalized = tuple(sorted({p.replace("\\", "/").lstrip("./") for p in changed_files if p.strip()}))
    pytest_targets: set[str] = set()
    run_ue_automation = False
    run_e2e_smoke = False
    run_docs_check = False
    run_boundary_check = False

    for path in normalized:
        if path.endswith(".md") or path.startswith(("docs/", ".agents/skills/")):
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
        if path.startswith("src/uerl/core/codec/"):
            run_boundary_check = True
            run_ue_automation = True
            run_e2e_smoke = True
            pytest_targets.add("tests/protocol")
        elif path.startswith("src/uerl/cli/"):
            run_docs_check = True
            run_boundary_check = True
            pytest_targets.update({"tests/python/unit/test_cli_main.py", "tests/tooling/test_import_isolation.py"})
            pytest_targets.add("tests/python/unit")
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
            pytest_targets.add("tests/python/unit")
        elif path.startswith("tests/e2e/"):
            run_ue_automation = True
            run_e2e_smoke = True
        elif path in deleted and path.endswith(".py") and path.startswith(("tests/python/unit/", "tests/tooling/")):
            # Only an explicit Git deletion can substitute the suite for a missing test.
            pytest_targets.add("tests/tooling" if path.startswith("tests/tooling/") else "tests/python/unit")
        elif path.startswith("tests/"):
            pytest_targets.add(path if path.endswith(".py") else "tests/tooling")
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

    return ImpactedTestPlan(
        changed_files=normalized,
        pytest_targets=tuple(sorted(pytest_targets)),
        run_ue_automation=run_ue_automation,
        run_e2e_smoke=run_e2e_smoke,
        run_docs_check=run_docs_check,
        run_boundary_check=run_boundary_check,
    )


def _git_changed_files(repo_root: Path, base: str) -> tuple[list[str], set[str]]:
    try:
        out = subprocess.check_output(
            ["git", "diff", "--name-status", f"{base}...HEAD"],
            cwd=repo_root,
            stderr=subprocess.DEVNULL,
            text=True,
        )
    except subprocess.CalledProcessError:
        out = subprocess.check_output(
            ["git", "diff", "--name-status", base, "HEAD"],
            cwd=repo_root,
            text=True,
        )
    # A rename has both paths; route the destination, matching git diff --name-only.
    rows = [line.split("\t") for line in out.splitlines() if line]
    return [row[-1] for row in rows], {row[-1] for row in rows if row[0] == "D"}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="main", help="Git ref to diff against (default: main).")
    parser.add_argument("--files", nargs="*", default=None, help="Explicit list of changed files (overrides git diff).")
    parser.add_argument("--json", action="store_true", help="Emit the impacted test plan as JSON.")
    parser.add_argument("--execute", action="store_true", help="Run the selected Python pytest targets immediately.")
    args = parser.parse_args(argv)

    if args.files is None:
        changed, deleted = _git_changed_files(REPO_ROOT, args.base)
        plan = plan_impacted_tests(changed, deleted=deleted)
    else:
        plan = plan_impacted_tests(args.files)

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
