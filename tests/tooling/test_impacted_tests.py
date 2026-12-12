"""Tests for scripts/select_impacted_tests.py PR verification routing."""

from __future__ import annotations

import json
import os
import subprocess
from pathlib import Path

import pytest
import yaml

from scripts import select_impacted_tests
from scripts.select_impacted_tests import main, plan_impacted_tests


def test_codec_edit_routes_protocol_ue_automation_and_e2e_smoke() -> None:
    plan = plan_impacted_tests(["src/uerl/core/codec/session.py"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is True
    assert "tests/protocol" in plan.pytest_targets


def test_cpp_robot_edit_routes_ue_automation_without_e2e_smoke() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLChaosPhysicsBackend.cpp"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is False
    assert "tests/tooling/test_arch_boundaries.py" in plan.pytest_targets


def test_cpp_worker_edit_routes_ue_automation_and_e2e_smoke() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLStepPipeline.cpp"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is True


def test_docs_only_edit_skips_pytest_and_ue() -> None:
    plan = plan_impacted_tests(["README.md"])
    assert plan.run_docs_check is True
    assert plan.run_ue_automation is False
    assert plan.run_e2e_smoke is False
    assert plan.pytest_targets == ()


def test_cli_json_output_exits_zero() -> None:
    assert main(["--files", "scripts/dev.py", "--json"]) == 0


def test_cpp_transport_edit_routes_e2e_smoke() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLTraining/Source/UERLTransport/Private/UERLSocketServer.cpp"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is True


def test_cli_edit_targets_existing_import_isolation_test() -> None:
    plan = plan_impacted_tests(["src/uerl/cli/main.py"])
    assert "tests/tooling/test_import_isolation.py" in plan.pytest_targets
    assert "tests/tooling/test_lightweight_host_import.py" not in plan.pytest_targets


def test_e2e_script_and_test_edits_route_e2e_smoke() -> None:
    assert plan_impacted_tests(["scripts/run_e2e.py"]).run_e2e_smoke is True
    assert plan_impacted_tests(["scripts/test_runner_support.py"]).run_e2e_smoke is True
    assert plan_impacted_tests(["tests/e2e/test_session_lifecycle.py"]).run_e2e_smoke is True


def test_preserve_dot_directories_and_normalize_windows_paths() -> None:
    workflow = ".github/workflows/ue-windows-checks.yml"
    plan = plan_impacted_tests(
        [workflow, r".\.github\workflows\ue-windows-checks.yml", "./.agents/skills/demo/data.yml"]
    )
    assert plan.changed_files == (".agents/skills/demo/data.yml", workflow)
    assert plan.run_docs_check and plan.run_boundary_check and plan.run_ue_automation
    assert plan.pytest_targets == ("tests/tooling",)


@pytest.mark.parametrize("path", ["protocol/bridge_protocol.json", "scripts/generate_protocol.py"])
def test_protocol_source_routes_both_sides_of_the_wire(path: str) -> None:
    plan = plan_impacted_tests([path])
    assert plan.run_ue_automation and plan.run_e2e_smoke and plan.run_boundary_check
    assert "tests/protocol" in plan.pytest_targets
    assert {"tests/tooling/test_protocol_codegen.py", "tests/tooling"}.intersection(plan.pytest_targets)


@pytest.mark.parametrize("suite", ["parity", "protocol"])
def test_missing_suite_does_not_silently_select_unrelated_tooling(
    suite: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(select_impacted_tests, "REPO_ROOT", tmp_path)
    (tmp_path / "tests/tooling").mkdir(parents=True)
    (tmp_path / "tests/tooling/test_unrelated.py").touch()
    (tmp_path / "tests/parity").mkdir()
    with pytest.raises(FileNotFoundError, match=f"tests/{suite}"):
        plan_impacted_tests([f"tests/{suite}/test_removed.py"])


def test_existing_test_stays_targeted_but_deleted_test_runs_its_suite() -> None:
    existing = "tests/tooling/test_impacted_tests.py"
    assert plan_impacted_tests([existing]).pytest_targets == (existing,)
    plan = plan_impacted_tests(["tests/tooling/test_removed.py", existing])
    assert plan.pytest_targets == ("tests/tooling",)


@pytest.mark.parametrize(
    "path",
    [
        "tests/parity/cases/policynet/generate_fixtures.py",
        "tests/parity/cases/policynet/phantomx_115.expected.json",
        "tests/parity/fixtures/policy_core_replay/golden_trajectory.json",
    ],
)
def test_parity_fixtures_route_consumers_not_generator_or_duplicate_files(path: str) -> None:
    plan = plan_impacted_tests([path])
    assert plan.run_ue_automation
    assert plan.pytest_targets == ("tests/parity",)
    combined = plan_impacted_tests([path, "src/uerl/policy/artifact.py"])
    assert combined.pytest_targets == ("tests/parity", "tests/python/unit/test_policy_artifact.py")


def test_git_rename_keeps_old_and_new_routes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    # Running from a Git hook must not direct this temporary repo's writes to the caller's index.
    for key in list(os.environ):
        if key.startswith("GIT_"):
            monkeypatch.delenv(key)
    monkeypatch.setenv("GIT_CONFIG_GLOBAL", os.devnull)

    def git(*args: str) -> None:
        subprocess.run(
            ["git", "-c", "user.name=Test", "-c", "user.email=test@example.org", *args], cwd=tmp_path, check=True
        )

    git("init", "-q")
    old = "tests/tooling/test_old.py"
    new = "tests/parity/test_new.py"
    for path in (old, new):
        (tmp_path / path).parent.mkdir(parents=True)
    (tmp_path / old).write_text("def test_moved(): pass\n", encoding="utf-8")
    (tmp_path / "tests/tooling/test_remaining.py").touch()
    git("add", "tests")
    git("commit", "-qm", "base")
    git("mv", old, new)
    git("commit", "-qm", "move")
    monkeypatch.setattr(select_impacted_tests, "REPO_ROOT", tmp_path)
    assert main(["--base", "HEAD~1", "--json"]) == 0
    plan = json.loads(capsys.readouterr().out)
    assert plan["changed_files"] == [new, old]
    assert plan["pytest_targets"] == [new, "tests/tooling"]


def test_windows_workflow_covers_protocol_and_shared_parity_inputs() -> None:
    path = select_impacted_tests.REPO_ROOT / ".github/workflows/ue-windows-checks.yml"
    workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    triggers = workflow["on"]["pull_request"]["paths"]
    assert {
        "protocol/**",
        "scripts/generate_protocol.py",
        "tests/parity/cases/**",
        "tests/parity/fixtures/**",
    }.issubset(triggers)


def test_self_hosted_job_requires_enabled_same_repository_pull_request() -> None:
    path = select_impacted_tests.REPO_ROOT / ".github/workflows/ue-windows-checks.yml"
    workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    assert set(workflow["on"]) == {"pull_request"}
    assert workflow["on"]["pull_request"]["branches"] == ["main"]
    assert workflow["permissions"] == {"contents": "read"}
    assert set(workflow["jobs"]) == {"ue-windows"}
    job = workflow["jobs"]["ue-windows"]
    assert job["runs-on"] == ["self-hosted", "Windows", "ue58"]
    assert job["if"] == (
        "vars.ENABLE_UE_WINDOWS_RUNNER == 'true' && github.event.pull_request.head.repo.full_name == github.repository"
    )
