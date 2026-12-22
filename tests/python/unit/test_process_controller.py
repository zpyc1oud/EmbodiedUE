import os
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import cast

import pytest

from kinegen.core.config import LaunchMode, SessionConfig
from kinegen.errors import SessionError
from kinegen.runtime.session import WorkerOwnership, WorkerProcessController
from kinegen.runtime.session.power_qos import training_qos
from kinegen.runtime.session.process import PopenFactory


def _power_policy(pid: int) -> tuple[int, int]:
    if sys.platform == "win32":
        import ctypes

        kernel = ctypes.WinDLL("kernel32")
        kernel.OpenProcess.restype = ctypes.c_void_p
        handle = ctypes.c_void_p(kernel.OpenProcess(0x1000, False, pid))
        assert handle
        try:
            state = (ctypes.c_uint32 * 3)(1, 0, 0)
            assert kernel.GetProcessInformation(handle, 4, ctypes.byref(state), ctypes.sizeof(state))
            return state[1], state[2]
        finally:
            kernel.CloseHandle(handle)
    pytest.skip("Windows process power throttling")


def test_training_qos_applies_to_owned_worker_and_restores_on_error() -> None:
    pid = os.getpid()
    initial = _power_policy(pid)
    controller = WorkerProcessController()
    config = SessionConfig(
        mode=LaunchMode.LAUNCH,
        worker_executable=Path(sys.executable),
        worker_args=("-c", "import time; time.sleep(30)"),
    )

    def interrupt_training() -> None:
        with training_qos():
            child = controller.launch(config).process
            assert child is not None
            for target in (pid, child.pid):
                control, state = _power_policy(target)
                assert control & 1 and not state & 1
            raise RuntimeError("interrupted")

    try:
        with pytest.raises(RuntimeError, match="interrupted"):
            interrupt_training()
        assert _power_policy(pid) == initial
    finally:
        controller.abort()


class _FakeProcess:
    def __init__(self, *, exits_naturally: bool = False) -> None:
        self.pid = 1234
        self.exits_naturally = exits_naturally
        self.terminated = False
        self.killed = False
        self.waited = False

    def poll(self) -> int | None:

        return 0 if self.terminated or self.killed else None

    def terminate(self) -> None:

        self.terminated = True

    def kill(self) -> None:

        self.killed = True

    def wait(self, timeout: float | None = None) -> int:

        self.waited = True
        if not self.exits_naturally and not self.terminated and not self.killed:
            raise subprocess.TimeoutExpired("fake-worker", timeout or 0.0)
        return 0


def test_launch_owns_and_reclaims_its_popen_handle() -> None:

    process = _FakeProcess()
    calls: list[list[str]] = []

    def popen(args: list[str], **_kwargs: object) -> _FakeProcess:

        calls.append(args)
        return process

    controller = WorkerProcessController(popen_factory=cast(PopenFactory, popen))
    handle = controller.launch(
        SessionConfig(
            mode=LaunchMode.LAUNCH,
            worker_executable=Path("Worker.exe"),
            worker_args=("--port", "1234"),
        ),
        extra_args=("-uerlperformancepath=C:/run/worker_stage_latency.jsonl",),
    )

    assert handle.ownership is WorkerOwnership.PROCESS
    assert calls == [
        [
            "Worker.exe",
            "--port",
            "1234",
            "-uerlperformancepath=C:/run/worker_stage_latency.jsonl",
        ]
    ]
    controller.close("test")
    assert process.terminated
    assert process.waited
    assert controller.handle is None
    print("[VERIFY] launch_owned_cleanup=PASS")


def test_close_waits_for_graceful_process_exit_before_forcing_termination() -> None:

    process = _FakeProcess(exits_naturally=True)
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: process))
    controller.launch(
        SessionConfig(
            mode=LaunchMode.LAUNCH,
            worker_executable=Path("Worker.exe"),
        )
    )

    controller.close("test")

    assert process.waited
    assert not process.terminated
    assert not process.killed


def test_attach_does_not_own_or_terminate_external_host() -> None:

    calls: list[list[str]] = []
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda args, **_kwargs: calls.append(args)))

    handle = controller.attach(SessionConfig(mode=LaunchMode.ATTACH))

    assert handle.ownership is WorkerOwnership.ATTACHED
    assert handle.process is None
    controller.close("test")
    assert calls == []


def test_launch_requires_an_executable_and_correct_mode() -> None:

    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: _FakeProcess()))

    with pytest.raises(SessionError, match="executable"):
        controller.launch(SessionConfig(mode=LaunchMode.LAUNCH))
    with pytest.raises(SessionError, match="LaunchMode"):
        controller.launch(SessionConfig(mode=LaunchMode.ATTACH, worker_executable=Path("Worker.exe")))


def test_prepare_port_file_creates_parent_dir_without_precreating_target() -> None:
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: _FakeProcess()))
    port_file = controller.prepare_port_file()
    port_dir = port_file.parent

    assert port_dir.is_dir()
    assert not port_file.exists()

    controller.close("cleanup_before_launch")
    assert not port_dir.exists()


def test_wait_for_port_reads_atomic_rename_and_cleans_temp_dir() -> None:
    process = _FakeProcess()
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: process))
    port_file = controller.prepare_port_file()
    port_dir = port_file.parent
    controller.launch(
        SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0),
        extra_args=(f"-uerlportfile={port_file.as_posix()}",),
    )

    def _publish_port() -> None:
        time.sleep(0.02)
        tmp_path = port_file.with_name(port_file.name + ".tmp")
        tmp_path.write_text("54321\n", encoding="ascii")
        tmp_path.replace(port_file)

    writer = threading.Thread(target=_publish_port, daemon=True)
    writer.start()
    bound_port = controller.wait_for_port(timeout_s=2.0)
    writer.join(timeout=2.0)

    assert bound_port == 54321
    assert not port_file.exists()
    assert not port_dir.exists()
    controller.close("done")


def test_wait_for_port_fails_fast_when_child_exits_early(tmp_path: Path) -> None:
    class _CrashingProcess(_FakeProcess):
        def poll(self) -> int | None:
            return 2

    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: _CrashingProcess()))
    port_file = controller.prepare_port_file()
    port_dir = port_file.parent
    controller.launch(SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0))
    log_path = tmp_path / "worker.log"

    start = time.perf_counter()
    with pytest.raises(SessionError, match=r"exited with code 2.*worker\.log"):
        controller.wait_for_port(timeout_s=30.0, log_path=log_path)
    elapsed_s = time.perf_counter() - start

    assert elapsed_s < 0.2
    assert not port_dir.exists()
    controller.close("cleanup")


@pytest.mark.parametrize(
    "raw_bytes",
    [b"", b"not-a-port\n", b"0\n", b"65536\n", b"-5\n", b"\xff\xfe"],
)
def test_wait_for_port_rejects_invalid_port_file_and_cleans_up(raw_bytes: bytes) -> None:
    process = _FakeProcess()
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, lambda _args, **_kwargs: process))
    port_file = controller.prepare_port_file()
    port_dir = port_file.parent
    controller.launch(SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0))
    port_file.write_bytes(raw_bytes)

    with pytest.raises(SessionError, match="port"):
        controller.wait_for_port(timeout_s=1.0)

    assert not port_dir.exists()
    controller.close("cleanup")


def test_port_dir_cleaned_up_on_launch_error_and_abort() -> None:
    def _failing_popen(_args: list[str], **_kwargs: object) -> _FakeProcess:
        raise OSError("spawn failed")

    failing_controller = WorkerProcessController(popen_factory=cast(PopenFactory, _failing_popen))
    port_file_fail = failing_controller.prepare_port_file()
    with pytest.raises(SessionError, match="launch failed"):
        failing_controller.launch(SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0))
    assert not port_file_fail.parent.exists()

    abort_controller = WorkerProcessController(
        popen_factory=cast(PopenFactory, lambda _args, **_kwargs: _FakeProcess())
    )
    port_file_abort = abort_controller.prepare_port_file()
    abort_controller.launch(SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0))
    abort_controller.abort("abort_before_wait")
    assert not port_file_abort.parent.exists()


def test_wait_for_port_retries_transient_permission_error(monkeypatch: pytest.MonkeyPatch) -> None:

    process = _FakeProcess()
    controller = WorkerProcessController(
        close_timeout_s=0.05,
        popen_factory=cast(PopenFactory, lambda _args, **_kwargs: process),
    )
    port_file = controller.prepare_port_file()
    port_file.write_text("49201\n", encoding="ascii")
    controller.launch(SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=0))

    original_read_text = Path.read_text
    attempts = 0

    def flaky_read_text(self: Path, *args: object, **kwargs: object) -> str:
        nonlocal attempts
        if self == port_file and attempts < 2:
            attempts += 1
            raise PermissionError("WinError 32: file locked during rename")
        return original_read_text(self, *args, **kwargs)  # type: ignore[arg-type]

    monkeypatch.setattr(Path, "read_text", flaky_read_text)
    bound_port = controller.wait_for_port(timeout_s=1.0)
    assert bound_port == 49201
    assert attempts == 2
    assert not port_file.parent.exists()
    controller.close()
