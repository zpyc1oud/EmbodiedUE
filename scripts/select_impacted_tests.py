"""Select the minimal tiered Python and UE test subset impacted by changed paths.

Avoids running the full 2400s UE suite for localized edits by mapping changed
repository paths to L0/L1 pytest targets and L2 UE Automation filter groups.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from dataclasses import asdict, dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]


@dataclass(frozen=True, slots=True)
class ImpactedTestPlan:
    """Tiered verification plan derived from changed repository paths."""

    changed_files: tuple[str, ...]
    tier: str
    pytest_targets: tuple[str, ...]
    ue_automation_filters: tuple[str, ...]
    requires_ue_build: bool
    run_docs_check: bool
    run_boundary_check: bool


def plan_impacted_tests(changed_files: list[str]) -> ImpactedTestPlan:
    """Map repository-relative changed paths to a minimal tiered verification plan."""

    normalized = tuple(sorted({p.replace("\\", "/").lstrip("./") for p in changed_files if p.strip()}))
    pytest_targets: set[str] = set()
    ue_filters: set[str] = set()
    requires_ue_build = False
    run_docs_check = False
    run_boundary_check = False

    for path in normalized:
        if path.endswith(".md") or path.startswith(("docs/", ".agents/skills/")):
            run_docs_check = True
            if path == "docs/feature-map.yaml":
                pytest_targets.add("tests/tooling/test_feature_map.py")
            if path == "docs/session-state-chart.md":
                pytest_targets.add("tests/protocol/unit/test_session_state_machine.py")
        if path.startswith("scripts/") or path in {"pyproject.toml", ".github/workflows/static-checks.yml"}:
            run_boundary_check = True
            pytest_targets.add("tests/tooling")
        if path.startswith("src/uerl/core/codec/"):
            run_boundary_check = True
            pytest_targets.add("tests/protocol")
            ue_filters.add("UERL.Unit.Transport")
        elif path.startswith("src/uerl/cli/"):
            run_docs_check = True
            run_boundary_check = True
            pytest_targets.update(
                {"tests/python/unit/test_cli_main.py", "tests/tooling/test_lightweight_host_import.py"}
            )
            pytest_targets.add("tests/python/unit")
        elif path.startswith("src/uerl/core/mdp/"):
            run_boundary_check = True
            pytest_targets.update(
                {"tests/parity", "tests/python/unit/test_plan_operators.py", "tests/python/unit/test_plan_executor.py"}
            )
            ue_filters.add("UERL.Unit.Policy")
        elif path.startswith("src/uerl/policy/"):
            run_boundary_check = True
            pytest_targets.update({"tests/parity/test_artifact_parity.py", "tests/python/unit/test_policy_artifact.py"})
            ue_filters.add("UERL.Unit.Policy")
        elif path.startswith("src/uerl/"):
            run_boundary_check = True
            pytest_targets.add("tests/python/unit")
        elif path.startswith("demos/BossArena/training/"):
            pytest_targets.add("demos/BossArena/training/tests")
        elif path.startswith("tests/"):
            pytest_targets.add(path if path.endswith(".py") else "tests/tooling")
        elif path.startswith("engine/Plugins/UERLEngine/Source/UERLPolicy"):
            requires_ue_build = True
            run_boundary_check = True
            ue_filters.add("UERL.Unit.Policy")
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")
        elif path.startswith("engine/Plugins/UERLEngine/Source/UERLRobot"):
            requires_ue_build = True
            run_boundary_check = True
            ue_filters.add("UERL.Unit.Robot")
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")
        elif path.startswith("engine/Plugins/UERLEngine/Source/"):
            requires_ue_build = True
            run_boundary_check = True
            ue_filters.add("UERL.Unit")
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")
        elif path.startswith("engine/Plugins/UERLTraining/Source/"):
            requires_ue_build = True
            run_boundary_check = True
            ue_filters.add("UERL.Unit.Worker")
            pytest_targets.add("tests/tooling/test_arch_boundaries.py")

    if requires_ue_build:
        tier = "L2-targeted-ue"
    elif pytest_targets and all(t.startswith(("tests/tooling", "tests/protocol")) for t in pytest_targets):
        tier = "L0-instant"
    elif pytest_targets:
        tier = "L1-fast-python"
    else:
        tier = "L0-docs-only"

    return ImpactedTestPlan(
        changed_files=normalized,
        tier=tier,
        pytest_targets=tuple(sorted(pytest_targets)),
        ue_automation_filters=tuple(sorted(ue_filters)),
        requires_ue_build=requires_ue_build,
        run_docs_check=run_docs_check,
        run_boundary_check=run_boundary_check,
    )


def _git_changed_files(repo_root: Path, base: str) -> list[str]:
    try:
        out = subprocess.check_output(
            ["git", "diff", "--name-only", f"{base}...HEAD"],
            cwd=repo_root,
            stderr=subprocess.DEVNULL,
            text=True,
        )
    except subprocess.CalledProcessError:
        out = subprocess.check_output(
            ["git", "diff", "--name-only", base],
            cwd=repo_root,
            text=True,
        )
    return [line.strip() for line in out.splitlines() if line.strip()]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="main", help="Git ref to diff against (default: main).")
    parser.add_argument("--files", nargs="*", default=None, help="Explicit list of changed files (overrides git diff).")
    parser.add_argument("--json", action="store_true", help="Emit the impacted test plan as JSON.")
    parser.add_argument("--execute", action="store_true", help="Run the selected Python pytest targets immediately.")
    args = parser.parse_args(argv)

    changed = list(args.files) if args.files is not None else _git_changed_files(REPO_ROOT, args.base)
    plan = plan_impacted_tests(changed)

    if args.json:
        print(json.dumps(asdict(plan), indent=2))
    else:
        print(f"Tier: {plan.tier} ({len(plan.changed_files)} changed file(s))")
        print(
            f"  boundary_check: {plan.run_boundary_check} | "
            f"docs_check: {plan.run_docs_check} | ue_build: {plan.requires_ue_build}"
        )
        if plan.pytest_targets:
            print(f"  pytest: {' '.join(plan.pytest_targets)}")
        if plan.ue_automation_filters:
            print(f"  ue_filters: {', '.join(plan.ue_automation_filters)}")

    if args.execute and plan.pytest_targets:
        result = subprocess.run([sys.executable, "-m", "pytest", "-q", *plan.pytest_targets], cwd=REPO_ROOT)
        return result.returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
