from __future__ import annotations

import subprocess
from pathlib import Path
from typing import Any

import pytest

from tests.e2e.support import shared_host, worker_runner


class _FakeProcess:
    def __init__(self, *, exit_code: int | None = None) -> None:
        self.returncode: int | None = exit_code
        self.terminated = False

    def poll(self) -> int | None:
        return self.returncode

    def terminate(self) -> None:
        self.terminated = True
        self.returncode = 0

    def kill(self) -> None:
        self.returncode = -9

    def wait(self, timeout: float | None = None) -> int:
        if self.returncode is None:
            raise subprocess.TimeoutExpired(cmd="fake", timeout=timeout or 0.0)
        return self.returncode


def test_shared_worker_host_consumes_port_file_and_forwards_selected_host(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.setattr(worker_runner, "ue_cmd", lambda: str(executable))
    monkeypatch.setattr(worker_runner, "uproject", lambda: str(project))
    monkeypatch.setenv("KINEGEN_TEST_OUTPUT_DIR", str(tmp_path / "logs"))

    launched_args: list[list[str]] = []
    fake_proc = _FakeProcess()

    def fake_popen(args: list[str], **kwargs: Any) -> _FakeProcess:
        launched_args.append(list(args))
        port_arg = next(item for item in args if item.startswith("-uerlportfile="))
        Path(port_arg.split("=", 1)[1]).write_text("41234\n", encoding="ascii")
        return fake_proc

    monkeypatch.setattr(subprocess, "Popen", fake_popen)

    pool = shared_host.SharedWorkerPool(tmp_path / "ports")
    try:
        with pool.session("/Engine/Maps/Entry", timeout_s=1.0) as port:
            assert port == 41234
            assert list((tmp_path / "ports").glob("*.port")) == []
            overrides = pool.attach_overrides("/Engine/Maps/Entry", port)
            assert overrides["session.mode"] == "attach"
            assert overrides["session.port"] == "41234"
            assert overrides["session.worker_executable"] == str(executable)
        assert len(launched_args) == 1
        argv = launched_args[0]
        assert argv[0] == str(executable)
        assert str(project) in argv
        assert "-uerlattach" in argv
        assert "-uerlreattach" in argv
        assert "-uerlhandshaketimeoutms=600000" in argv
    finally:
        pool.close_all()
    assert fake_proc.terminated is True


def test_shared_worker_pool_invalidates_failed_or_uncleaned_session_and_rejects_bad_port(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    executable = tmp_path / "selected-engine.exe"
    project = tmp_path / "selected-host.uproject"
    executable.touch()
    project.touch()
    monkeypatch.setattr(worker_runner, "ue_cmd", lambda: str(executable))
    monkeypatch.setattr(worker_runner, "uproject", lambda: str(project))
    monkeypatch.setenv("KINEGEN_TEST_OUTPUT_DIR", str(tmp_path / "logs"))
    processes: list[_FakeProcess] = []
    ports_to_publish = iter(["41001\n", "41002\n", "0\n"])

    def fake_popen(args: list[str], **kwargs: Any) -> _FakeProcess:
        proc = _FakeProcess()
        processes.append(proc)
        port_arg = next(item for item in args if item.startswith("-uerlportfile="))
        Path(port_arg.split("=", 1)[1]).write_text(next(ports_to_publish), encoding="ascii")
        return proc

    monkeypatch.setattr(subprocess, "Popen", fake_popen)

    def _abort_first_session() -> None:
        with pool.session("/Engine/Maps/Entry", timeout_s=1.0) as first_port:
            assert first_port == 41001
            raise RuntimeError("uncleaned session")

    pool = shared_host.SharedWorkerPool(tmp_path / "ports")
    try:
        with pytest.raises(RuntimeError, match="uncleaned"):
            _abort_first_session()
        assert processes[0].terminated is True

        second_port = pool.acquire("/Engine/Maps/Entry", timeout_s=1.0)
        assert second_port == 41002
        assert len(processes) == 2

        with pytest.raises(RuntimeError, match="invalid port"):
            pool.acquire("/Engine/Maps/Entry", timeout_s=0.05)
        assert processes[1].terminated is True
        assert len(processes) == 3
    finally:
        pool.close_all()
