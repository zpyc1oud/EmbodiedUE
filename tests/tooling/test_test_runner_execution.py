"""Run small real subprocesses and independent Automation completion fixtures."""

from __future__ import annotations

import argparse
import socket
import subprocess
import sys
from pathlib import Path
from unittest.mock import Mock

import pytest
import yaml

from scripts.testing import run_all_tests, run_e2e
from scripts.testing.test_runner_support import (
    ProgressSnapshot,
    TestRun,
    _stop_windows_process,
    format_progress_line,
    parse_progress_from_text,
    positive_int,
    positive_seconds,
)


@pytest.mark.parametrize("value", ["0", "-1", "nan", "inf"])
def test_timeout_must_be_positive_finite(value: str) -> None:
    with pytest.raises(argparse.ArgumentTypeError):
        positive_seconds(value)


def test_stage_output_and_summary_are_isolated(tmp_path: Path) -> None:
    first = TestRun(tmp_path, ["Python", "later"], 10)
    second = TestRun(tmp_path, ["Python"], 10)
    assert first.directory != second.directory
    assert first.run(0, [sys.executable, "-c", "print('unique evidence')"]) == 0
    assert first.stages[0].status == "passed"
    assert first.stages[1].status == "not_run"
    assert Path(str(first.stages[0].log)).read_text().strip() == "unique evidence"
    report = yaml.safe_load((first.directory / "summary.yaml").read_text())
    assert report["stages"][0]["returncode"] == 0
    assert report["stages"][1]["command"] is None
    assert yaml.safe_load((second.directory / "summary.yaml").read_text())["stages"][0]["status"] == "not_run"


def test_nonzero_exit_and_launch_error_are_failures(tmp_path: Path) -> None:
    run = TestRun(tmp_path, ["failing", "missing"], 10)
    assert run.run(0, [sys.executable, "-c", "raise SystemExit(7)"]) == 7
    assert run.stages[0].returncode == 7
    assert run.run(1, [str(tmp_path / "missing-executable")]) == 2
    assert [stage.status for stage in run.stages] == ["failed", "failed"]


def test_timeout_stops_owned_child_and_leaves_unrelated_process(tmp_path: Path) -> None:
    run = TestRun(tmp_path, ["slow", "later"], 0.5)
    unrelated = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    try:
        assert run.run(0, [sys.executable, "-c", "import time; print('started', flush=True); time.sleep(30)"]) == 124
        assert run.stages[0].status == "timed_out"
        assert run.stages[0].returncode is not None
        assert run.stages[1].status == "not_run"
        assert unrelated.poll() is None
        assert "started" in Path(str(run.stages[0].log)).read_text()
    finally:
        unrelated.terminate()
        unrelated.wait(timeout=10)


def test_interrupt_records_result_and_cleans_owned_process(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    process = Mock()
    process.pid = 12345
    process.wait.side_effect = KeyboardInterrupt
    process.poll.return_value = -15
    monkeypatch.setattr("scripts.testing.test_runner_support.subprocess.Popen", Mock(return_value=process))
    cleanup = Mock()
    monkeypatch.setattr("scripts.testing.test_runner_support.stop_owned_process", cleanup)
    run = TestRun(tmp_path, ["interrupt", "later"], 10)
    assert run.run(0, ["selected-child"]) == 130
    cleanup.assert_called_once_with(process)
    assert [stage.status for stage in run.stages] == ["interrupted", "not_run"]


@pytest.mark.parametrize(
    "content,expected",
    [
        (None, 1),
        ("Test Completed. Result={Success} Name={test} Path={UERL.Unit.test}\n", 1),
        ("**** TEST COMPLETE. EXIT CODE: 0 ****\n", 1),
        (
            "Test Completed. Result={Success} Name={test} Path={UERL.Unit.test}\n"
            "**** TEST COMPLETE. EXIT CODE: 0 ****\n",
            0,
        ),
    ],
)
def test_automation_requires_current_log_and_completion(tmp_path: Path, content: str | None, expected: int) -> None:
    run = TestRun(tmp_path, ["UE"], 10)
    run.stages[0].status = "passed"
    # A successful old log in the parent directory must not be used.
    (tmp_path / "UERLHost.log").write_text(
        "Test Completed. Result={Success} Name={test} Path={UERL.Unit.test}\n**** TEST COMPLETE. EXIT CODE: 0 ****",
    )
    log = run.directory / "01.ue.log"
    if content is not None:
        log.write_text(content)
    assert run.check_automation(0, log, 1) == expected
    assert run.stages[0].status == ("passed" if expected == 0 else "failed")


def test_e2e_command_preserves_selection() -> None:
    assert run_e2e.pytest_command("session", "timeout") == [
        sys.executable,
        "-m",
        "pytest",
        "-v",
        "-s",
        "tests/e2e/test_session_lifecycle.py",
        "-k",
        "timeout",
    ]


def test_full_runner_stops_after_python_failure(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    execute = Mock(return_value=9)
    monkeypatch.setattr(TestRun, "run", execute)
    configure = Mock()
    monkeypatch.setattr(TestRun, "configure_host", configure)
    assert run_all_tests.main(["--output-dir", str(tmp_path)]) == 9
    assert execute.call_count == 1
    configure.assert_not_called()


def test_windows_cleanup_targets_only_owned_pid(monkeypatch: pytest.MonkeyPatch) -> None:
    process = Mock()
    process.pid = 12345
    process.poll.return_value = None
    command = Mock()
    monkeypatch.setattr("scripts.testing.test_runner_support.subprocess.run", command)
    _stop_windows_process(process)
    assert command.call_args.args[0] == ["taskkill", "/PID", "12345", "/T", "/F"]
    assert command.call_args.kwargs["check"] is True
    process.wait.assert_called_once_with(timeout=10)


def test_windows_cleanup_does_not_target_an_exited_pid(monkeypatch: pytest.MonkeyPatch) -> None:
    process = Mock()
    process.pid = 12345
    process.poll.return_value = 0
    command = Mock()
    monkeypatch.setattr("scripts.testing.test_runner_support.subprocess.run", command)
    _stop_windows_process(process)
    command.assert_not_called()


def test_cleanup_failure_is_visible(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    process = Mock()
    process.pid = 12345
    process.wait.side_effect = subprocess.TimeoutExpired("child", 1)
    process.poll.return_value = None
    monkeypatch.setattr("scripts.testing.test_runner_support.subprocess.Popen", Mock(return_value=process))
    monkeypatch.setattr(
        "scripts.testing.test_runner_support.stop_owned_process", Mock(side_effect=PermissionError("denied"))
    )
    run = TestRun(tmp_path, ["slow"], 1)
    assert run.run(0, ["owned-child"]) == 124
    assert run.stages[0].status == "timed_out"
    assert "cleanup failed" in str(run.stages[0].detail)


@pytest.mark.parametrize("missing_declared_case", [False, True])
def test_full_runner_passes_paths_and_uses_distinct_automation_logs(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    missing_declared_case: bool,
) -> None:
    executable = tmp_path / "editor.exe"
    project = tmp_path / "host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.delenv("UERL_HOST_PROFILE", raising=False)
    monkeypatch.setattr(Path, "home", lambda: tmp_path)
    commands: list[list[str]] = []

    def execute(self: TestRun, index: int, command: list[str]) -> int:
        commands.append(command)
        self.stages[index].status = "passed"
        if index in {1, 2, 3}:
            log_argument = next(arg for arg in command if arg.startswith("-abslog="))
            names = run_all_tests.selected_automation_cases()[index - 1]
            if missing_declared_case and index == 1:
                names = tuple(name for name in names if name != "UERL.Integration.Policy.DeclaredInputs.GameContract")
            Path(log_argument.removeprefix("-abslog=")).write_text(
                "".join(f"Test Completed. Result={{Success}} Name={{test}} Path={{{name}}}\n" for name in names)
                + "**** TEST COMPLETE. EXIT CODE: 0 ****\n",
            )
        return 0

    monkeypatch.setattr(TestRun, "run", execute)
    assert run_all_tests.main(
        [
            "--output-dir",
            str(tmp_path / "reports"),
            "--ue-executable",
            str(executable),
            "--project",
            str(project),
        ]
    ) == (1 if missing_declared_case else 0)
    if missing_declared_case:
        assert len(commands) == 2
        return
    assert len(commands) == 5
    assert all(command[:2] == [str(executable), str(project)] for command in commands[1:4])
    logs = [next(arg for arg in command if arg.startswith("-abslog=")) for command in commands[1:4]]
    assert len(set(logs)) == 3
    assert "-ExecCmds=Automation RunTests UERL.Integration.PhysicsResponse;Quit" in commands[3]
    assert commands[-1] == [sys.executable, "-m", "pytest", "-v", "-s", "tests/e2e"]


def test_native_registrations_have_one_execution_owner() -> None:
    groups = run_all_tests.selected_automation_cases()
    assert "UERL.Integration.Policy.DeclaredInputs.GameContract" in groups[0]
    assert "UERL.Integration.Policy.RobotMovement.ZeroCodeStandingNavInputAndAIController" in groups[0]
    assert "UERL.Integration.Robot.GenericSkeletalMesh.DeploymentPreservesCollisionAndUsesGroundChannel" in groups[1]
    assert run_all_tests.PHYSICS_RESPONSE_CASES
    assert all(name.startswith("UERL.Integration.PhysicsResponse.") for name in run_all_tests.PHYSICS_RESPONSE_CASES)


def test_missing_native_filter_is_rejected(monkeypatch: pytest.MonkeyPatch) -> None:
    groups = list(run_all_tests.UE_AUTOMATION_GROUPS)
    label, _ = groups[0]
    groups[0] = (label, "UERL.DoesNotExist")
    monkeypatch.setattr(run_all_tests, "UE_AUTOMATION_GROUPS", tuple(groups))
    with pytest.raises(ValueError, match="execution owner"):
        run_all_tests.selected_automation_cases()


def _linux_process_exited(state_file: Path) -> bool:
    # The kernel can reap the child between exists() and read_text(). Read once.
    try:
        state = state_file.read_text().split(") ", 1)[1].split()[0]
    except FileNotFoundError:
        return True
    return state == "Z"  # Exited and awaiting reaping by the container's init.


@pytest.mark.parametrize("content,exited", [(None, True), ("12 (python) Z 1", True), ("12 (python) S 1", False)])
def test_owned_process_exit_probe_accepts_reaping_but_rejects_a_live_child(
    tmp_path: Path,
    content: str | None,
    exited: bool,
) -> None:
    state_file = tmp_path / "stat"
    if content is not None:
        state_file.write_text(content)
    assert _linux_process_exited(state_file) is exited


@pytest.mark.skipif(sys.platform != "linux", reason="Inspect the owned descendant through Linux /proc")
def test_timeout_stops_descendant_that_ignores_termination(tmp_path: Path) -> None:
    import time

    descendant = "import signal,time; signal.signal(signal.SIGTERM, signal.SIG_IGN); time.sleep(30)"
    code = (
        "import subprocess,sys,time; "
        f"child=subprocess.Popen([sys.executable, '-c', {descendant!r}]); "
        "print(child.pid, flush=True); time.sleep(30)"
    )
    run = TestRun(tmp_path, ["tree"], 2)
    assert run.run(0, [sys.executable, "-c", code]) == 124
    child_pid = int(Path(str(run.stages[0].log)).read_text().strip())
    state_file = Path(f"/proc/{child_pid}/stat")
    deadline = time.monotonic() + 2
    while not _linux_process_exited(state_file) and time.monotonic() < deadline:
        time.sleep(0.02)
    assert _linux_process_exited(state_file)


def test_report_write_failure_after_spawn_still_cleans_child(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    run = TestRun(tmp_path, ["report failure"], 10)
    process = Mock()
    process.pid = 12345
    process.poll.return_value = None
    monkeypatch.setattr("scripts.testing.test_runner_support.subprocess.Popen", Mock(return_value=process))
    monkeypatch.setattr(run, "save", Mock(side_effect=[None, OSError("disk full"), None]))
    cleanup = Mock()
    monkeypatch.setattr("scripts.testing.test_runner_support.stop_owned_process", cleanup)
    assert run.run(0, ["owned-child"]) == 2
    assert run.stages[0].status == "failed"
    assert run.stages[0].detail == "disk full"
    cleanup.assert_called_once_with(process)


@pytest.mark.parametrize(
    "results",
    [
        "Test Completed. Result={Fail} Name={failed} Path={UERL.Unit.failed}\n",
        "Test Completed. Result={Success} Name={same} Path={UERL.Unit.same}\n" * 2,
    ],
)
def test_automation_rejects_failure_or_duplicate_even_with_exit_zero(tmp_path: Path, results: str) -> None:
    run = TestRun(tmp_path, ["UE"], 10)
    log = run.directory / "ue.log"
    log.write_text(results + "**** TEST COMPLETE. EXIT CODE: 0 ****\n", encoding="utf-8")
    assert run.check_automation(0, log, 1) == 1
    assert run.stages[0].status == "failed"


def test_raw_connect_failure_reclaims_launched_worker(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    from tests.e2e.support import socket_negative

    process = Mock()
    stopped = Mock()
    monkeypatch.setattr(socket_negative, "_launch", Mock(return_value=process))
    monkeypatch.setattr(socket_negative, "worker_log_path", lambda name: str(tmp_path / name))
    monkeypatch.setattr(socket_negative, "_connect_raw", Mock(side_effect=TimeoutError("connect deadline")))
    monkeypatch.setattr(socket_negative, "_stop_process", stopped)
    with pytest.raises(TimeoutError, match="connect deadline"):
        socket_negative.run_timeout_and_half_close()
    stopped.assert_called_once_with(process)


def test_raw_connect_uses_remaining_startup_budget(monkeypatch: pytest.MonkeyPatch) -> None:
    from tests.e2e.support import socket_negative

    connect = Mock(return_value=Mock())
    monkeypatch.setattr(socket, "create_connection", connect)
    socket_negative._connect_raw(1234, timeout_s=7)
    assert 6.9 < connect.call_args.kwargs["timeout"] <= 7


@pytest.mark.parametrize("primary_failure", [False, True])
def test_worker_cleanup_attempts_all_resources_and_preserves_primary(
    monkeypatch: pytest.MonkeyPatch,
    primary_failure: bool,
) -> None:
    from tests.e2e.support import worker_runner

    env = Mock()
    session = Mock()
    process = Mock()
    env.close.side_effect = OSError("env close")
    session.close.side_effect = OSError("session close")
    process.poll.return_value = None
    stopped = Mock(return_value=0)
    monkeypatch.setattr(worker_runner, "_stop_process", stopped)
    if primary_failure:
        primary = RuntimeError("original test failure")

        def _raise_with_cleanup() -> None:
            try:
                raise primary
            finally:
                worker_runner._cleanup_run(env, session, process, reason="test", terminate_host=True)

        with pytest.raises(RuntimeError, match="original test failure") as raised:
            _raise_with_cleanup()
        assert raised.value is primary
        assert len(primary.__notes__) == 2
    else:
        with pytest.raises(OSError, match="env close"):
            worker_runner._cleanup_run(env, session, process, reason="test", terminate_host=True)
    session.close.assert_called_once_with("test")
    process.terminate.assert_called_once()
    stopped.assert_called_once_with(process)


@pytest.mark.skipif(sys.platform != "win32", reason="Windows owned process tree cleanup")
def test_training_timeout_reclaims_real_windows_descendant(tmp_path: Path) -> None:
    if sys.platform != "win32":
        pytest.skip("Windows owned process tree cleanup")
    import ctypes
    import time

    from tests.e2e.support.worker_runner import run_owned_command

    pid_file = tmp_path / "owned-child.pid"
    code = (
        "import subprocess,sys,time; "
        "child=subprocess.Popen([sys.executable,'-c','import time; time.sleep(30)']); "
        f"open({str(pid_file)!r},'w').write(str(child.pid)); "
        "time.sleep(30)"
    )
    with pytest.raises(subprocess.TimeoutExpired):
        run_owned_command([sys.executable, "-c", code], cwd=tmp_path, timeout=2)
    child_pid = int(pid_file.read_text())
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    kernel.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]
    deadline = time.monotonic() + 3
    while True:
        handle = kernel.OpenProcess(0x1000, False, child_pid)
        if not handle:
            break
        try:
            exit_code = ctypes.c_ulong()
            assert kernel.GetExitCodeProcess(handle, ctypes.byref(exit_code))
            if exit_code.value != 259:
                break
        finally:
            kernel.CloseHandle(handle)
        assert time.monotonic() < deadline, f"owned descendant {child_pid} survived timeout"
        time.sleep(0.02)


def test_phase_helper_rejects_unknown_mode_without_launch(monkeypatch: pytest.MonkeyPatch) -> None:
    from tests.e2e.support import phase1

    launch = Mock(side_effect=AssertionError("invalid selection reached UE"))
    monkeypatch.setattr(phase1, "run_negative_gate", launch)
    with pytest.raises(SystemExit) as error:
        phase1.main(["typo"])
    assert error.value.code == 2
    launch.assert_not_called()


@pytest.mark.parametrize("fault", ["missing", "unrelated", "duplicate", "assertion", "partial", "none", "nominal"])
def test_physics_runner_requires_every_named_case(tmp_path: Path, fault: str) -> None:
    names = list(run_all_tests.PHYSICS_RESPONSE_CASES)
    if fault in {"missing", "unrelated"}:
        names.pop()
    if fault == "unrelated":
        names.append("UERL.Unit.Unrelated")
    if fault == "duplicate":
        names[-1] = names[0]
    if fault == "none":
        names = []
    rows = [
        f"Test Completed. Result={{{'Fail' if fault == 'assertion' and i == 0 else 'Success'}}} "
        f"Name={{case}} Path={{{name}}}\n"
        for i, name in enumerate(names)
    ]
    if fault != "partial":
        rows.append("**** TEST COMPLETE. EXIT CODE: 0 ****\n")
    run = TestRun(tmp_path, ["physical response"], 10)
    log = run.directory / "physics.log"
    log.write_text("".join(rows))
    assert run.check_automation(
        0,
        log,
        len(run_all_tests.PHYSICS_RESPONSE_CASES),
        required_names=run_all_tests.PHYSICS_RESPONSE_CASES,
    ) == (0 if fault == "nominal" else 1)


def test_positive_int_rejects_zero_and_negative() -> None:
    assert positive_int("3") == 3
    with pytest.raises(argparse.ArgumentTypeError):
        positive_int("0")
    with pytest.raises(argparse.ArgumentTypeError):
        positive_int("-2")


def test_progress_parsers_and_formatter_handle_automation_and_pytest() -> None:
    auto_text = (
        "Test Completed. Result={Success} Name={One} Path={UERL.Unit.One}\n"
        "Test Completed. Result={Fail} Name={Two} Path={UERL.Unit.Two}\n"
    )
    auto_snap = parse_progress_from_text("automation", auto_text, configured_total=4)
    assert auto_snap.done == 2
    assert auto_snap.total == 4
    assert auto_snap.percent == 50
    assert auto_snap.passed == 1
    assert auto_snap.failed == 1
    assert "UERL.Unit.Two" in auto_snap.last_case

    verbose_pytest = (
        "collected 5 items / 3 deselected / 2 selected\n"
        "tests/e2e/test_a.py::test_one PASSED\n"
        "tests/e2e/test_a.py::test_two SKIPPED\n"
        "tests/e2e/test_a.py::test_three\n"
    )
    v_snap = parse_progress_from_text("pytest", verbose_pytest)
    assert v_snap.total == 2
    assert v_snap.done == 2
    assert v_snap.passed == 1
    assert v_snap.skipped == 1
    assert v_snap.percent == 100
    assert "test_three" in v_snap.last_case

    quiet_pytest = "..Fs   [ 80%]\n"
    q_snap = parse_progress_from_text("pytest", quiet_pytest)
    assert q_snap.done == 4
    assert q_snap.passed == 2
    assert q_snap.failed == 1
    assert q_snap.skipped == 1
    assert q_snap.percent == 80

    line = format_progress_line(
        "[Stage 1/5]",
        ProgressSnapshot(done=2, total=4, percent=50, passed=2, last_case="test_one"),
        65.0,
        ascii_only=True,
    )
    assert "[#########" in line
    assert "50%" in line
    assert "2/4" in line
    assert "01:05" in line


def test_e2e_shard_planner_isolates_terrain_heavy_files_and_covers_all_files() -> None:
    assert run_e2e.plan_e2e_shards("all", 1) == [["tests/e2e"]]
    expected_files = sorted(
        path.relative_to(run_e2e.REPO_ROOT).as_posix() for path in (run_e2e.REPO_ROOT / "tests/e2e").rglob("test_*.py")
    )
    shards_2 = run_e2e.plan_e2e_shards("all", 2)
    assert len(shards_2) == 2
    assert sorted(path for shard in shards_2 for path in shard) == expected_files

    shards_4 = run_e2e.plan_e2e_shards("all", 4)
    terrain_shards = [
        idx
        for idx, shard in enumerate(shards_4)
        if any(Path(path).name in {"test_event_manager.py", "test_terrain_curriculum.py"} for path in shard)
    ]
    assert len(terrain_shards) == 1


def test_parallel_runner_aggregates_outcomes_and_enforces_timeout(tmp_path: Path) -> None:
    run = TestRun(tmp_path, ["fast-ok", "fast-fail"], 10, show_progress=False)
    rc = run.run_parallel(
        [
            (0, [sys.executable, "-c", "print('ok', flush=True)"]),
            (1, [sys.executable, "-c", "raise SystemExit(3)"]),
        ],
        max_workers=2,
    )
    assert rc == 3
    assert [stage.status for stage in run.stages] == ["passed", "failed"]

    timeout_run = TestRun(tmp_path, ["slow-a", "slow-b"], 0.6, show_progress=False)
    rc_to = timeout_run.run_parallel(
        [
            (0, [sys.executable, "-c", "import time; time.sleep(30)"]),
            (1, [sys.executable, "-c", "import time; time.sleep(30)"]),
        ],
        max_workers=2,
    )
    assert rc_to == 124
    assert all(stage.status == "timed_out" for stage in timeout_run.stages)


def test_full_runner_fast_preset_uses_parallel_shards(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    executable = tmp_path / "editor.exe"
    project = tmp_path / "host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.delenv("UERL_HOST_PROFILE", raising=False)
    monkeypatch.setattr(Path, "home", lambda: tmp_path)
    parallel_batches: list[tuple[int, list[tuple[int, list[str]]]]] = []

    def fake_parallel(
        self: TestRun,
        tasks: list[tuple[int, list[str]]],
        *,
        max_workers: int,
        stagger_s: float = 0.0,
    ) -> int:
        del stagger_s
        parallel_batches.append((max_workers, list(tasks)))
        groups = run_all_tests.selected_automation_cases()
        for stage_index, command in tasks:
            self.stages[stage_index].status = "passed"
            abslog = next((arg.removeprefix("-abslog=") for arg in command if arg.startswith("-abslog=")), None)
            if abslog is not None:
                auto_idx = stage_index - (len(self.stages) - len(run_e2e.plan_e2e_shards("all", 2)) - 3)
                names = groups[auto_idx]
                Path(abslog).write_text(
                    "".join(f"Test Completed. Result={{Success}} Name={{test}} Path={{{name}}}\n" for name in names)
                    + "**** TEST COMPLETE. EXIT CODE: 0 ****\n",
                    encoding="utf-8",
                )
        return 0

    monkeypatch.setattr(TestRun, "run_parallel", fake_parallel)
    assert (
        run_all_tests.main(
            [
                "--python-jobs",
                "4",
                "--automation-jobs",
                "3",
                "--fast",
                "--no-progress",
                "--output-dir",
                str(tmp_path / "fast-reports"),
                "--ue-executable",
                str(executable),
                "--project",
                str(project),
            ]
        )
        == 0
    )
    assert [batch[0] for batch in parallel_batches] == [4, 3, 2]
    assert len(parallel_batches[1][1]) == 3

    serial_calls: list[int] = []
    e2e_batches: list[int] = []

    def fake_serial(self: TestRun, index: int, command: list[str]) -> int:
        serial_calls.append(index)
        self.stages[index].status = "passed"
        abslog = next((arg.removeprefix("-abslog=") for arg in command if arg.startswith("-abslog=")), None)
        if abslog is not None:
            names = run_all_tests.selected_automation_cases()[index - 1]
            Path(abslog).write_text(
                "".join(f"Test Completed. Result={{Success}} Name={{test}} Path={{{name}}}\n" for name in names)
                + "**** TEST COMPLETE. EXIT CODE: 0 ****\n",
                encoding="utf-8",
            )
        return 0

    def fake_fast_parallel(
        self: TestRun,
        tasks: list[tuple[int, list[str]]],
        *,
        max_workers: int,
        stagger_s: float = 0.0,
    ) -> int:
        del stagger_s
        e2e_batches.append(max_workers)
        for stage_index, _ in tasks:
            self.stages[stage_index].status = "passed"
        return 0

    monkeypatch.setattr(TestRun, "run", fake_serial)
    monkeypatch.setattr(TestRun, "run_parallel", fake_fast_parallel)
    assert (
        run_all_tests.main(
            [
                "--fast",
                "--no-progress",
                "--output-dir",
                str(tmp_path / "fast-default-reports"),
                "--ue-executable",
                str(executable),
                "--project",
                str(project),
            ]
        )
        == 0
    )
    assert serial_calls == [0, 1, 2, 3]
    assert e2e_batches == [2]


def test_explicit_e2e_files_reach_one_host_configured_pytest_command(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    files = ["tests/e2e/test_cartpole_worker.py", "tests/e2e/test_fresh_policy_game.py"]
    host = Mock(return_value=True)
    execute = Mock(return_value=7)
    monkeypatch.setattr(TestRun, "configure_host", host)
    monkeypatch.setattr(TestRun, "run", execute)
    args = ["--files", *files, "--files", files[1], "-k", "worker", "--output-dir", str(tmp_path)]
    assert run_e2e.main(args) == 7
    host.assert_called_once()
    execute.assert_called_once_with(0, [sys.executable, "-m", "pytest", "-v", "-s", *files, "-k", "worker"])


@pytest.mark.parametrize(
    "arguments",
    [
        ["tests/e2e/../tooling/test_dev_cli.py"],
        ["tests/e2e/test_missing.py"],
        ["tests/e2e/support/host.py"],
        ["tests/e2e/test_cartpole_worker.py", "--suite", "worker"],
        ["tests/e2e/test_cartpole_worker.py", "--suite", "all"],
        ["tests/e2e/test_cartpole_worker.py", "--jobs", "2"],
    ],
)
def test_invalid_e2e_files_do_not_launch_a_host(arguments: list[str], monkeypatch: pytest.MonkeyPatch) -> None:
    host = Mock(return_value=False)
    monkeypatch.setattr(TestRun, "configure_host", host)
    with pytest.raises(SystemExit) as error:
        run_e2e.main(["--files", *arguments])
    assert error.value.code == 2
    host.assert_not_called()
