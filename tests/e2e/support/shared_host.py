"""Manage persistent per-map headless UE hosts for E2E test reuse."""

from __future__ import annotations

import os
import re
import subprocess
import time
from collections.abc import Iterator
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass
from pathlib import Path

from tests.e2e.support import worker_runner
from tests.e2e.support.host import worker_log_path
from tests.e2e.support.worker_runner import REPO_ROOT, _stop_process
from uerl.core.config import PresentationMode
from uerl.core.config.snapshot import decode_worker_args
from uerl.training import build_launch_overrides


def _map_slug(map_name: str) -> str:
    slug = re.sub(r"[^A-Za-z0-9]+", "_", map_name).strip("_").lower()
    return slug or "map"


@dataclass
class SharedWorkerHost:
    """One persistent headless UE process listening with ``-uerlattach -uerlreattach``."""

    map_name: str
    port_file: Path
    log_path: Path
    process: subprocess.Popen[str]
    _resources: ExitStack

    @classmethod
    def launch(cls, map_name: str, port_file: Path, log_path: Path) -> SharedWorkerHost:
        port_file.parent.mkdir(parents=True, exist_ok=True)
        port_file.unlink(missing_ok=True)
        overrides = build_launch_overrides(
            ue_executable=Path(worker_runner.UE_CMD),
            project=Path(worker_runner.UPROJECT),
            map_name=map_name,
            port=0,
            presentation=PresentationMode.NONE,
        )
        worker_args = [
            *decode_worker_args(overrides["session.worker_args"]),
            "-uerlattach",
            "-uerlreattach",
            "-uerlhandshaketimeoutms=600000",
            f"-uerlportfile={port_file.as_posix()}",
        ]
        resources = ExitStack()
        try:
            log_file = resources.enter_context(log_path.open("w", encoding="utf-8", errors="replace"))
            process = subprocess.Popen(
                [worker_runner.UE_CMD, *worker_args],
                stdout=log_file,
                stderr=subprocess.STDOUT,
                cwd=REPO_ROOT,
                text=True,
            )
        except BaseException:
            resources.close()
            raise
        return cls(
            map_name=map_name,
            port_file=port_file,
            log_path=log_path,
            process=process,
            _resources=resources,
        )

    def is_alive(self) -> bool:
        return self.process.poll() is None

    def acquire_port(self, timeout_s: float = 120.0) -> int:
        """Wait for UE to publish a fresh port file, then consume it immediately."""
        deadline = time.monotonic() + timeout_s
        while True:
            exit_code = self.process.poll()
            if exit_code is not None:
                raise RuntimeError(
                    f"Shared UE host for {self.map_name} exited with code {exit_code}; see {self.log_path}"
                )
            if self.port_file.is_file():
                try:
                    raw = self.port_file.read_text(encoding="ascii").strip()
                except OSError:
                    raw = ""
                if raw:
                    port = int(raw)
                    if port <= 0 or port > 65535:
                        raise RuntimeError(f"Shared UE host wrote invalid port '{raw}' to {self.port_file}")
                    self.port_file.unlink(missing_ok=True)
                    return port
            if time.monotonic() >= deadline:
                raise TimeoutError(
                    f"Timed out waiting {timeout_s:.1f}s for shared UE host port file {self.port_file}; "
                    f"see {self.log_path}"
                )
            time.sleep(0.02)

    def close(self) -> None:
        try:
            if self.process.poll() is None:
                self.process.terminate()
            _stop_process(self.process)
        finally:
            self._resources.close()
            self.port_file.unlink(missing_ok=True)


class SharedWorkerPool:
    """Lazy per-map pool of persistent UE hosts, scoped to one pytest process."""

    def __init__(self, base_dir: Path) -> None:
        self._base_dir = base_dir
        self._hosts: dict[str, SharedWorkerHost] = {}
        self._generation = 0

    def _start_host(self, map_name: str) -> SharedWorkerHost:
        self._generation += 1
        slug = _map_slug(map_name)
        port_file = self._base_dir / f"shared_{slug}_{os.getpid()}_{self._generation}.port"
        log_path = Path(worker_log_path(f"_ue_shared_{slug}"))
        host = SharedWorkerHost.launch(map_name, port_file, log_path)
        self._hosts[map_name] = host
        return host

    def _ensure_host(self, map_name: str) -> tuple[SharedWorkerHost, bool]:
        host = self._hosts.get(map_name)
        if host is not None and host.is_alive():
            return host, False
        if host is not None:
            self.invalidate(map_name)
        return self._start_host(map_name), True

    def acquire(self, map_name: str, *, timeout_s: float = 120.0) -> int:
        """Acquire the bound port of the persistent host for ``map_name``."""
        host, fresh = self._ensure_host(map_name)
        try:
            return host.acquire_port(timeout_s=timeout_s)
        except BaseException:
            self.invalidate(map_name)
            if fresh:
                raise
            restarted = self._start_host(map_name)
            return restarted.acquire_port(timeout_s=timeout_s)

    @contextmanager
    def session(self, map_name: str, *, timeout_s: float = 120.0) -> Iterator[int]:
        """Yield a fresh attached port and invalidate the host if the session aborts."""
        port = self.acquire(map_name, timeout_s=timeout_s)
        try:
            yield port
        except BaseException:
            self.invalidate(map_name)
            raise

    def attach_overrides(self, map_name: str, port: int) -> dict[str, str]:
        """Return resolved Session overrides attaching to an already acquired port."""
        return {
            **build_launch_overrides(
                ue_executable=Path(worker_runner.UE_CMD),
                project=Path(worker_runner.UPROJECT),
                map_name=map_name,
                port=port,
                presentation=PresentationMode.NONE,
            ),
            "session.mode": "attach",
        }

    def invalidate(self, map_name: str) -> None:
        host = self._hosts.pop(map_name, None)
        if host is not None:
            host.close()

    def close_all(self) -> None:
        for map_name in list(self._hosts):
            self.invalidate(map_name)


@contextmanager
def map_overrides(
    shared_host: SharedWorkerPool | None,
    map_name: str,
    *,
    timeout_s: float = 120.0,
) -> Iterator[dict[str, str]]:
    """Yield Session overrides using the shared host when provided."""
    if shared_host is not None:
        with shared_host.session(map_name, timeout_s=timeout_s) as port:
            yield shared_host.attach_overrides(map_name, port)
        return
    yield build_launch_overrides(
        ue_executable=Path(worker_runner.UE_CMD),
        project=Path(worker_runner.UPROJECT),
        map_name=map_name,
        presentation=PresentationMode.NONE,
    )
