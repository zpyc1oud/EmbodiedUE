"""Control launch / attach Worker ownership at the OS process boundary."""

from __future__ import annotations

import shutil
import subprocess
import tempfile
import time
from collections.abc import Sequence
from contextlib import suppress
from dataclasses import dataclass
from enum import StrEnum
from pathlib import Path
from typing import Any, Protocol

from ...core.config.models import LaunchMode, SessionConfig
from ...errors import SessionError


class WorkerOwnership(StrEnum):
    """Identify whether Python owns the Worker process."""

    PROCESS = "process"
    ATTACHED = "attached"


@dataclass(frozen=True, slots=True)
class ProcessHandle:
    """Record the ownership and process handle created for one Session.

    ``PROCESS`` handles contain the exact ``Popen`` object created by launch;
    ``ATTACHED`` handles contain no process object because Python must not
    terminate an externally owned Worker.
    """

    ownership: WorkerOwnership
    process: subprocess.Popen[Any] | None


class PopenFactory(Protocol):
    """Create a child process for launch mode."""

    def __call__(self, args: Sequence[str], **kwargs: Any) -> subprocess.Popen[Any]:
        """Start one Worker child process.

        Args:
            args: Executable and arguments passed to the child process.
            kwargs: Process-construction options owned by the controller.

        Returns:
            The exact process handle retained for later ownership cleanup.
        """


class WorkerProcessController:
    """Launch or attach one Worker without scanning or killing process names."""

    def __init__(self, popen_factory: PopenFactory | None = None, close_timeout_s: float = 5.0) -> None:
        """Create an empty ownership controller.

        Args:
            popen_factory: Optional process factory for launch tests or custom
                process creation.
            close_timeout_s: Maximum wait for graceful termination and, after
                kill, the maximum wait for final process exit.
        """

        self._popen_factory = popen_factory or subprocess.Popen
        self._close_timeout_s = close_timeout_s
        self._handle: ProcessHandle | None = None
        self._port_dir: Path | None = None
        self._port_file: Path | None = None

    @property
    def handle(self) -> ProcessHandle | None:
        """Return the current ownership handle, if a Session is open.

        Returns:
            The exact launch/attach record, or ``None`` after close and before
            the first ownership operation.
        """

        return self._handle

    def prepare_port_file(self) -> Path:
        """Allocate a unique, non-existent path for atomic UE port-file handoff."""

        self._ensure_empty()
        self._cleanup_port_file()
        port_dir = Path(tempfile.mkdtemp(prefix="uerl-port-"))
        port_file = port_dir / "bridge.port"
        self._port_dir = port_dir
        self._port_file = port_file
        return port_file

    def wait_for_port(
        self,
        *,
        timeout_s: float,
        poll_interval_s: float = 0.01,
        log_path: Path | None = None,
    ) -> int:
        """Poll until the launched Worker publishes its bound port or exits early."""

        handle = self._handle
        port_file = self._port_file
        if handle is None or handle.ownership is not WorkerOwnership.PROCESS or handle.process is None:
            raise SessionError("wait_for_port requires a launched Worker process")
        if port_file is None:
            raise SessionError("wait_for_port requires a prepared port file")
        process = handle.process
        deadline = time.monotonic() + timeout_s
        log_hint = f"; see log {log_path}" if log_path is not None else ""
        try:
            while True:
                port = _parse_port_file(port_file)
                if port is not None:
                    return port
                exit_code = process.poll()
                if exit_code is not None:
                    raise SessionError(
                        f"Worker process exited with code {exit_code} before publishing bound port{log_hint}"
                    )
                remaining = deadline - time.monotonic()
                if remaining <= 0.0:
                    raise SessionError(
                        f"Timed out after {timeout_s:.2f}s waiting for Worker port file {port_file}{log_hint}"
                    )
                time.sleep(min(poll_interval_s, remaining))
        finally:
            self._cleanup_port_file()

    def launch(self, config: SessionConfig, *, extra_args: Sequence[str] = ()) -> ProcessHandle:
        """Launch a Worker and retain the exact Popen handle for cleanup.

        Args:
            config: A ``LaunchMode.LAUNCH`` SessionConfig with a Worker
                executable and its argument tuple.

        Returns:
            A ``PROCESS`` handle containing the created child process.

        Raises:
            SessionError: If the mode, executable, controller state, or OS
                launch operation is invalid.

        Side effects:
            Start one child process and make this controller non-empty. The
            controller never discovers or terminates unrelated processes.
        """

        try:
            if config.mode is not LaunchMode.LAUNCH:
                raise SessionError("launch requires LaunchMode.LAUNCH")
            if config.worker_executable is None:
                raise SessionError("launch requires a Worker executable")
            self._ensure_empty()
            args = [str(config.worker_executable), *config.worker_args, *extra_args]
            try:
                process = self._popen_factory(args, stdin=subprocess.DEVNULL)
            except OSError as exc:
                raise SessionError("Worker process launch failed") from exc
        except Exception:
            self._cleanup_port_file()
            raise
        self._handle = ProcessHandle(WorkerOwnership.PROCESS, process)
        return self._handle

    def attach(self, config: SessionConfig) -> ProcessHandle:
        """Record an external host attachment without taking process ownership.

        Args:
            config: An ``ATTACH`` SessionConfig whose external Worker endpoint
                is already expected to exist.

        Returns:
            An ``ATTACHED`` handle with no owned process object.

        Raises:
            SessionError: If the mode is not ATTACH or this controller already
                owns a launch/attach record.

        Side effects:
            Record attachment state only. No process is started, scanned, or
            stopped.
        """

        if config.mode is not LaunchMode.ATTACH:
            raise SessionError("attach requires LaunchMode.ATTACH")
        self._ensure_empty()
        self._handle = ProcessHandle(WorkerOwnership.ATTACHED, None)
        return self._handle

    def close(self, reason: str = "session_close") -> None:
        """Close the owned process only; an attached host remains running.

        Args:
            reason: Audit text accepted for Session symmetry; process termination
                itself does not depend on this value.

        Side effects:
            Clear the ownership handle. A launched process is terminated and
            killed only after the graceful wait expires; an attached process is
            never touched. Repeated calls are no-ops.
        """
        del reason

        self._cleanup_port_file()
        handle, self._handle = self._handle, None
        if handle is None or handle.ownership is WorkerOwnership.ATTACHED or handle.process is None:
            return
        process = handle.process
        if process.poll() is not None:
            return
        try:
            process.wait(timeout=self._close_timeout_s)
        except subprocess.TimeoutExpired:
            process.terminate()
            try:
                process.wait(timeout=self._close_timeout_s)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=self._close_timeout_s)

    def abort(self, reason: str = "session_abort") -> None:
        """Immediately terminate an owned process without waiting ``close_timeout_s``.

        Args:
            reason: Audit text accepted for Session symmetry; process termination
                itself does not depend on this value.

        Side effects:
            Clear the ownership handle and immediately terminate/kill a launched
            process without blocking on graceful exit. Attached processes are
            never touched. Repeated calls are no-ops.
        """
        del reason

        self._cleanup_port_file()
        handle, self._handle = self._handle, None
        if handle is None or handle.ownership is WorkerOwnership.ATTACHED or handle.process is None:
            return
        process = handle.process
        if process.poll() is not None:
            return
        with suppress(OSError):
            process.terminate()
        if process.poll() is None:
            with suppress(OSError):
                process.kill()

    def _cleanup_port_file(self) -> None:
        port_dir, self._port_dir = self._port_dir, None
        self._port_file = None
        if port_dir is not None:
            with suppress(OSError):
                shutil.rmtree(port_dir, ignore_errors=True)

    def _ensure_empty(self) -> None:
        if self._handle is not None:
            raise SessionError("Worker process controller already owns a session")


def _parse_port_file(port_file: Path) -> int | None:
    try:
        raw = port_file.read_text(encoding="ascii")
    except (FileNotFoundError, PermissionError):
        return None
    except UnicodeDecodeError as exc:
        raise SessionError(f"Worker wrote non-ASCII port file {port_file}") from exc
    stripped = raw.strip()
    try:
        port = int(stripped)
    except ValueError as exc:
        raise SessionError(f"Worker wrote invalid port file {port_file}: {raw!r}") from exc
    if not 1 <= port <= 65535:
        raise SessionError(f"Worker wrote out-of-range port {port} in {port_file}")
    return port
