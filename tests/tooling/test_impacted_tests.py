"""Tests for scripts/select_impacted_tests.py PR verification routing."""

from __future__ import annotations

import json
import subprocess

import pytest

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


@pytest.mark.parametrize("suite", ["tests/python/unit", "tests/tooling"])
def test_deleted_test_selects_its_suite_only_for_git_deletions(
    suite: str, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    removed = f"{suite}/test_deleted.py"
    existing = "tests/tooling/test_impacted_tests.py"

    def diff(command: list[str], **kwargs: object) -> str:
        assert "--name-status" in command
        return f"D\t{removed}\nM\t{existing}\n"

    monkeypatch.setattr(subprocess, "check_output", diff)
    assert main(["--base", "main", "--json"]) == 0
    plan = json.loads(capsys.readouterr().out)
    assert plan["changed_files"] == [removed, existing]
    assert plan["pytest_targets"] == [suite, existing]
    assert main(["--files", removed, "--json"]) == 0
    assert json.loads(capsys.readouterr().out)["pytest_targets"] == [removed]
