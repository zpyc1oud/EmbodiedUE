from __future__ import annotations

import json
import subprocess
from pathlib import Path

import pytest
import yaml

from scripts import dev
from scripts.testing.select_impacted_tests import main, plan_impacted_tests


def test_codec_edit_routes_protocol_ue_automation_and_e2e_smoke() -> None:
    plan = plan_impacted_tests(["src/kinegen/core/codec/session.py"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is True
    assert "tests/protocol" in plan.pytest_targets


def test_cpp_robot_edit_routes_ue_automation_without_e2e_smoke() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLBoundRobotBatch.cpp"])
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


def test_cli_json_output_exits_zero(capsys: pytest.CaptureFixture[str]) -> None:
    workflow = ".github/workflows/ue-windows-checks.yml"
    for path in (workflow, "././" + workflow, r".\.github\workflows\ue-windows-checks.yml"):
        assert main(["--files", path, "--json"]) == 0
        assert json.loads(capsys.readouterr().out) == {
            "changed_files": [workflow],
            "pytest_targets": ["tests/tooling"],
            "run_ue_automation": True,
            "run_e2e_smoke": False,
            "e2e_targets": [],
            "run_docs_check": False,
            "run_boundary_check": True,
        }
    assert main(["--files", "scripts/dev.py", "--json"]) == 0
    dev_plan = json.loads(capsys.readouterr().out)
    assert dev_plan["pytest_targets"] == ["tests/tooling"]
    assert dev_plan["run_docs_check"] is True


@pytest.mark.parametrize("name", ["guide.md", "notes/probe.yaml"])
def test_dotted_documentation_paths_keep_their_identity(name: str) -> None:
    path = f"docs/sub.dir/{name}"
    plan = plan_impacted_tests([path, "./" + path])
    assert plan.changed_files == (path,)
    assert plan.run_docs_check and not plan.pytest_targets


@pytest.mark.parametrize("values", [[], ["  "]])
def test_empty_explicit_input_cannot_pass_without_checks(values: list[str]) -> None:
    with pytest.raises(SystemExit) as error:
        main(["--files", *values, "--execute"])
    assert error.value.code == 2


@pytest.mark.parametrize("path", ["../tests/python/unit/test_cli_main.py", r"tests\..\scripts\dev.py"])
def test_parent_paths_are_not_repo_files(path: str) -> None:
    with pytest.raises(SystemExit) as error:
        main(["--files", path, "--json"])
    assert error.value.code == 2


@pytest.mark.parametrize(
    ("path", "required"),
    [
        (
            "tests/python/builders.py",
            ["tests/python/unit", "tests/python/integration", "tests/parity/test_phantomx_observation_plan.py"],
        ),
        (
            "tests/python/unit/robot_shape_fixtures.py",
            ["tests/python/unit", "tests/python/integration", "tests/parity/test_phantomx_observation_plan.py"],
        ),
        (
            "tests/python/run_config_files.py",
            ["tests/python/unit/test_training_runner.py", "tests/python/unit/test_phantomx_training_events.py"],
        ),
        (
            "tests/python/unit/task_fixtures.py",
            ["tests/python/unit/test_task_capabilities.py", "tests/python/unit/test_policy_trace.py"],
        ),
        ("tests/e2e/support/physical_probe.py", ["tests/tooling/test_physical_probe_config.py"]),
        (
            "tests/e2e/test_phantomx_physical_response.py",
            ["tests/tooling/test_physical_probe_config.py", "tests/python/unit/test_physical_oracles.py"],
        ),
        (
            "tests/terrain.py",
            [
                "tests/python/unit/test_resume_state.py",
                "tests/python/unit/test_training_runner.py",
                "tests/tooling/test_test_runner_paths.py",
            ],
        ),
        ("tests/e2e/test_phantomx_worker.py", ["tests/tooling/test_test_runner_paths.py"]),
        ("tests/e2e/test_event_manager.py", ["tests/tooling/test_test_runner_paths.py"]),
        ("tests/e2e/test_terrain_curriculum.py", ["tests/tooling/test_test_runner_paths.py"]),
        ("tests/e2e/test_phantomx_walk_export.py", ["tests/tooling/test_test_runner_paths.py"]),
        ("tests/parity/cases/scale/scalar.json", ["tests/parity/test_operator_parity.py"]),
        (
            "tests/parity/cases/inputs/contract.json",
            ["tests/parity", "tests/python/unit/test_input_persistence.py", "tests/python/integration/test_session.py"],
        ),
        (
            "tests/parity/cases/artifact/tiny_mlp.onnx",
            ["tests/parity", "tests/python/unit/test_policy_artifact.py", "tests/tooling/test_deploy_into_project.py"],
        ),
        (
            "tests/parity/cases/phantomx_variants/walk_flat.expected.json",
            ["tests/parity", "tests/python/unit/test_phantomx_walk.py"],
        ),
        ("tests/parity/cases/controller/cartpole_controller.onnx", ["tests/python/unit/test_input_persistence.py"]),
        ("tests/e2e/support/__init__.py", ["tests/python/unit/test_physical_oracles.py", "tests/tooling"]),
        ("tests/parity/helpers.py", ["tests/parity/test_deploy_parity.py"]),
        ("tests/protocol/support/socket_client.py", ["tests/protocol/integration/test_socket_bridge_client.py"]),
        (
            "tests/e2e/support/host.py",
            ["tests/tooling/test_test_runner_paths.py", "tests/tooling/test_test_runner_execution.py"],
        ),
        (
            "tests/e2e/support/physical_oracles.py",
            ["tests/python/unit/test_physical_oracles.py", "tests/tooling/test_physical_probe_config.py"],
        ),
        (
            "src/kinegen/training/export.py",
            [
                "tests/python/unit",
                "tests/python/integration/test_direct_task_entrypoint_equivalence.py",
                "tests/parity",
            ],
        ),
        (
            "src/kinegen/cli/export.py",
            ["tests/python/integration/test_direct_task_entrypoint_equivalence.py", "tests/parity"],
        ),
        (
            "src/kinegen/training/runner.py",
            [
                "tests/python/integration/test_algorithm_preflight.py",
                "tests/python/integration/test_train_resume_config.py",
            ],
        ),
    ],
)
def test_shared_changes_cover_their_consumers_without_running_helpers(path: str, required: list[str]) -> None:
    targets = plan_impacted_tests([path]).pytest_targets
    assert path not in targets
    assert not any(target.startswith("tests/e2e") for target in targets)
    for consumer in required:
        assert any(consumer == target or consumer.startswith(target + "/") for target in targets), consumer


def test_mixed_files_preserve_the_union_and_never_restore_deleted_targets() -> None:
    removed = "tests/parity/test_phantomx_observation_plan.py"
    plan = plan_impacted_tests(
        ["tests/python/builders.py", "./tests/terrain.py", removed, "README.md"],
        deleted=[r".\tests\parity\test_phantomx_observation_plan.py"],
    )
    assert plan.run_docs_check
    assert removed not in plan.pytest_targets
    assert {"tests/parity", "tests/python/unit", "tests/python/integration"} <= set(plan.pytest_targets)


def test_cpp_transport_edit_routes_e2e_smoke() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLTraining/Source/UERLTransport/Private/UERLSocketServer.cpp"])
    assert plan.run_ue_automation is True
    assert plan.run_e2e_smoke is True


def test_cli_edit_targets_existing_import_isolation_test() -> None:
    plan = plan_impacted_tests(["src/kinegen/cli/main.py"])
    assert "tests/tooling/test_import_isolation.py" in plan.pytest_targets
    assert "tests/tooling/test_lightweight_host_import.py" not in plan.pytest_targets


@pytest.mark.parametrize(
    ("path", "smoke"),
    [
        ("scripts/dev.py", True),
        ("scripts/testing/run_all_tests.py", False),
        ("scripts/testing/run_e2e.py", True),
        ("scripts/testing/select_impacted_tests.py", False),
        ("scripts/testing/test_runner_support.py", True),
    ],
)
def test_windows_runner_changes_reach_the_requested_jobs(path: str, smoke: bool) -> None:
    workflow = Path(__file__).resolve().parents[2] / ".github/workflows/ue-windows-checks.yml"
    config = yaml.load(workflow.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    assert path in config["on"]["pull_request"]["paths"]
    plan = plan_impacted_tests([path])
    assert plan.run_ue_automation
    assert plan.run_e2e_smoke is smoke


def test_e2e_test_edits_route_e2e_smoke() -> None:
    assert plan_impacted_tests(["tests/e2e/test_session_lifecycle.py"]).run_e2e_smoke is True


@pytest.mark.parametrize("suite", ["tests/python/unit", "tests/python/integration", "tests/tooling"])
def test_deleted_test_selects_its_suite_only_for_git_deletions(
    suite: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    removed = f"{suite}/test_deleted.py"
    existing = "tests/tooling/test_impacted_tests.py"
    moved = "tests/parity/test_old.py"
    destination = "tests/protocol/unit/test_new.py"

    def git(*args: str) -> None:
        subprocess.run(
            ["git", "-c", "user.name=Tests", "-c", "user.email=test@example.org", *args],
            cwd=tmp_path,
            check=True,
            capture_output=True,
        )

    git("init", "-q")
    for path in (removed, existing, moved):
        file = tmp_path / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(path, encoding="utf-8")
    git("add", ".")
    git("commit", "-qm", "base")
    git("rm", "-q", removed)
    (tmp_path / destination).parent.mkdir(parents=True)
    git("mv", moved, destination)
    (tmp_path / existing).write_text("changed", encoding="utf-8")
    git("commit", "-qam", "change")

    monkeypatch.setattr("scripts.testing.select_impacted_tests.REPO_ROOT", tmp_path)
    assert main(["--base", "HEAD^", "--json"]) == 0
    plan = json.loads(capsys.readouterr().out)
    assert plan["changed_files"] == sorted([removed, existing, moved, destination])
    assert plan["pytest_targets"] == sorted([suite, existing, "tests/parity", destination])
    assert main(["--files", removed, "--json"]) == 0
    assert json.loads(capsys.readouterr().out)["pytest_targets"] == [removed]


@pytest.mark.parametrize("missing", ["tests/python/unit/test_typo.py", "tests/python/missing_helper.py"])
def test_missing_explicit_input_cannot_be_masked_by_a_suite(
    missing: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr("scripts.testing.select_impacted_tests.REPO_ROOT", tmp_path)
    with pytest.raises(SystemExit) as error:
        main(["--files", missing, "--execute"])
    assert error.value.code == 2
    assert missing in capsys.readouterr().err


@pytest.mark.parametrize("path", ["tests/shared_fixtures.py", "another_package/entry.py"])
def test_unknown_shared_inputs_do_not_produce_an_empty_or_unrelated_plan(path: str) -> None:
    assert {"tests/python/unit", "tests/python/integration", "tests/protocol", "tests/parity", "tests/tooling"} <= set(
        plan_impacted_tests([path]).pytest_targets
    )


@pytest.mark.parametrize(
    ("source", "targets"),
    [
        (
            "src/kinegen/policy/reference.py",
            ["tests/parity/test_deploy_parity.py", "tests/parity/test_deploy_variable_dt.py"],
        ),
        ("src/kinegen/core/mdp/managers/reward.py", ["tests/python/unit/test_reward_manager.py"]),
        (
            "src/kinegen/core/mdp/lib/rewards.py",
            ["tests/python/unit/test_reward_manager.py", "tests/python/unit/test_mdp_building_blocks.py"],
        ),
    ],
)
def test_changed_behavior_reaches_its_pytest_consumers(source: str, targets: list[str]) -> None:
    plan = plan_impacted_tests([source])
    for target in targets:
        assert any(target == root or target.startswith(root + "/") for root in plan.pytest_targets), target


def test_changed_e2e_files_extend_smoke_without_duplicates_or_deleted_files() -> None:
    changed = "tests/e2e/test_cartpole_worker.py"
    removed = "tests/e2e/test_deleted.py"
    smoke = ["tests/e2e/test_direct_env_stepping.py", "tests/e2e/test_session_lifecycle.py"]
    plan = plan_impacted_tests([*smoke, changed, removed], deleted=[removed])
    assert sorted(plan.e2e_targets) == sorted([*smoke, changed])
    assert not plan.pytest_targets


@pytest.mark.parametrize(("child_exit", "expected_exit"), [(0, 2), (7, 7)])
def test_execute_preserves_python_failure_before_pending_ue(
    monkeypatch: pytest.MonkeyPatch,
    child_exit: int,
    expected_exit: int,
) -> None:
    commands: list[list[str]] = []

    def run(command: list[str], **kwargs: object) -> subprocess.CompletedProcess[bytes]:
        commands.append(command)
        return subprocess.CompletedProcess(command, child_exit)

    monkeypatch.setattr(subprocess, "run", run)
    assert main(["--files", "src/kinegen/core/mdp/managers/reward.py", "--execute"]) == expected_exit
    assert len(commands) == 1
    assert "--strict-config" in commands[0] and "--strict-markers" in commands[0]
    assert any(target in commands[0] for target in ("tests/python/unit", "tests/python/unit/test_reward_manager.py"))


@pytest.mark.parametrize(
    ("path", "consumers"),
    [
        ("tests/terrain.py", {"test_event_manager.py", "test_phantomx_worker.py", "test_terrain_curriculum.py"}),
        ("tests/e2e/support/physical_oracles.py", {"test_phantomx_physical_response.py"}),
        ("tests/e2e/support/physical_probe.py", {"test_phantomx_physical_response.py"}),
        ("tests/e2e/support/socket_negative.py", {"test_cartpole_worker.py"}),
        ("tests/e2e/support/phase1.py", {"test_cartpole_worker.py"}),
        ("tests/protocol/support/socket_client.py", {"test_cartpole_worker.py"}),
        ("tests/e2e/conftest.py", {"test_cartpole_worker.py", "test_terrain_curriculum.py"}),
        ("tests/e2e/support/shared_host.py", {"test_phantomx_physical_response.py", "test_event_manager.py"}),
        ("tests/e2e/support/worker_runner.py", {"test_fresh_policy_game.py", "test_phantomx_walk_export.py"}),
    ],
)
def test_shared_helpers_route_to_their_real_worker_consumers(path: str, consumers: set[str]) -> None:
    plan = plan_impacted_tests([path])
    assert {f"tests/e2e/{name}" for name in consumers} <= set(plan.e2e_targets)
    assert plan.run_e2e_smoke


@pytest.mark.parametrize(
    ("changed", "child_status", "expected_status", "message"),
    [
        (["README.md"], 0, 2, "No Python tests"),
        (["tests/e2e/test_fresh_policy_game.py"], 0, 2, "UE checks"),
        (["tests/e2e/test_fresh_policy_game.py", "tests/python/unit/test_reward_manager.py"], 0, 2, "UE checks"),
        (["tests/e2e/test_fresh_policy_game.py", "tests/python/unit/test_reward_manager.py"], 5, 5, ""),
        (["tests/python/unit/test_reward_manager.py"], 0, 0, ""),
    ],
)
def test_impacted_execution_reports_only_completed_python_work(
    changed: list[str],
    child_status: int,
    expected_status: int,
    message: str,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    commands: list[list[str]] = []

    def run(command: list[str], **kwargs: object) -> subprocess.CompletedProcess[bytes]:
        commands.append(command)
        return subprocess.CompletedProcess(command, child_status)

    monkeypatch.setattr(subprocess, "run", run)
    inputs = [arg for path in changed for arg in ("--files", path)]
    assert dev.main(["test", "impacted", *inputs, "--execute"]) == expected_status
    output = capsys.readouterr()
    error = output.err
    if message == "UE checks":
        assert "not run" in error
        assert "--ue-automation-only" in error
        assert "test e2e --files" in error and changed[0] in error
        assert all(path in output.out for path in changed)
    if message:
        assert message in error
    else:
        assert not error
    targets = [path for path in changed if path.startswith("tests/python/")]
    assert [[arg for arg in cmd if arg.startswith("tests/")] for cmd in commands] == ([targets] if targets else [])


def test_policy_module_edits_route_full_parity_suite() -> None:
    plan = plan_impacted_tests(["src/kinegen/policy/e2e_graph.py"])
    assert "tests/parity" in plan.pytest_targets
    assert "tests/python/unit/test_policy_artifact.py" in plan.pytest_targets
    assert plan.run_ue_automation is True
    assert plan.run_boundary_check is True


def test_working_tree_includes_uncommitted_untracked_and_deleted_files(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    def git(*args: str) -> None:
        subprocess.run(
            ["git", "-c", "user.name=Tests", "-c", "user.email=test@example.org", *args],
            cwd=tmp_path,
            check=True,
            capture_output=True,
        )

    git("init", "-q")
    tracked = tmp_path / "src/kinegen/policy/e2e_graph.py"
    removed = tmp_path / "tests/python/unit/test_old.py"
    tracked.parent.mkdir(parents=True, exist_ok=True)
    removed.parent.mkdir(parents=True, exist_ok=True)
    tracked.write_text("v1\n", encoding="utf-8")
    removed.write_text("pass\n", encoding="utf-8")
    git("add", ".")
    git("commit", "-qm", "base")

    tracked.write_text("v2\n", encoding="utf-8")
    removed.unlink()
    untracked = tmp_path / "tests/tooling/test_new_untracked.py"
    untracked.parent.mkdir(parents=True, exist_ok=True)
    untracked.write_text("pass\n", encoding="utf-8")

    monkeypatch.setattr("scripts.testing.select_impacted_tests.REPO_ROOT", tmp_path)
    assert main(["--base", "HEAD", "--working-tree", "--json"]) == 0
    plan = json.loads(capsys.readouterr().out)
    assert set(plan["changed_files"]) == {
        "src/kinegen/policy/e2e_graph.py",
        "tests/python/unit/test_old.py",
        "tests/tooling/test_new_untracked.py",
    }
    assert "tests/parity" in plan["pytest_targets"]
    assert "tests/python/unit" in plan["pytest_targets"]
    assert "tests/tooling/test_new_untracked.py" in plan["pytest_targets"]
    assert "tests/python/unit/test_old.py" not in plan["pytest_targets"]

    with pytest.raises(SystemExit) as error:
        main(["--working-tree", "--files", "README.md"])
    assert error.value.code == 2


def test_impacted_execute_supports_parallel_shards(monkeypatch: pytest.MonkeyPatch) -> None:
    commands: list[list[str]] = []

    def fake_run(command: list[str], **kwargs: object) -> subprocess.CompletedProcess[bytes]:
        del kwargs
        commands.append(command)
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(subprocess, "run", fake_run)
    rc = dev.main(["test", "impacted", "--files", "tests/parity/helpers.py", "--execute", "-j", "2"])
    assert rc == 0
    assert len(commands) == 2
    assert all("--strict-config" in cmd and "--strict-markers" in cmd for cmd in commands)
