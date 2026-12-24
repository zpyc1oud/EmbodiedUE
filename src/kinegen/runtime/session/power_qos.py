from __future__ import annotations

import ctypes
import logging
import sys
from collections.abc import Iterator
from contextlib import contextmanager
from contextvars import ContextVar

if sys.platform == "win32":
    _training = ContextVar("kinegen_training", default=False)
    _kernel = ctypes.WinDLL("kernel32")
    _kernel.OpenProcess.restype = ctypes.c_void_p
    _PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    _PROCESS_SET_INFORMATION = 0x0200
    _PROCESS_POWER_THROTTLING = 4
    _EXECUTION_SPEED = 1
    _CURRENT_PROCESS = ctypes.c_void_p(-1)
    _log = logging.getLogger(__name__)

    class _PowerState(ctypes.Structure):
        _fields_ = [("version", ctypes.c_uint32), ("control", ctypes.c_uint32), ("state", ctypes.c_uint32)]

    def _set_power(handle: ctypes.c_void_p, state: _PowerState) -> None:
        if not _kernel.SetProcessInformation(
            handle, _PROCESS_POWER_THROTTLING, ctypes.byref(state), ctypes.sizeof(state)
        ):
            raise ctypes.WinError()

    def _high_qos(handle: ctypes.c_void_p) -> _PowerState:
        old = _PowerState(1, 0, 0)
        if not _kernel.GetProcessInformation(handle, _PROCESS_POWER_THROTTLING, ctypes.byref(old), ctypes.sizeof(old)):
            raise ctypes.WinError()
        # Control the execution-speed bit explicitly, preserving the timer-resolution policy.
        _set_power(handle, _PowerState(1, old.control | _EXECUTION_SPEED, old.state & ~_EXECUTION_SPEED))
        return old

    @contextmanager
    def training_qos() -> Iterator[None]:
        """Keep Windows from treating background physics and learning as efficiency work."""
        try:
            old = _high_qos(_CURRENT_PROCESS)
        except OSError as error:
            _log.warning("Could not enable Windows HighQoS for training: %s", error)
            old = None
        token = _training.set(True)
        try:
            yield
        finally:
            _training.reset(token)
            if old is not None:
                try:
                    _set_power(_CURRENT_PROCESS, old)
                except OSError as error:
                    _log.warning("Could not restore Windows training QoS: %s", error)

    def configure_training_worker(pid: int) -> None:
        if not _training.get():
            return
        handle = ctypes.c_void_p(
            _kernel.OpenProcess(_PROCESS_QUERY_LIMITED_INFORMATION | _PROCESS_SET_INFORMATION, False, pid)
        )
        try:
            if not handle:
                raise ctypes.WinError()
            _high_qos(handle)
        except OSError as error:
            _log.warning("Could not enable Windows HighQoS for worker %d: %s", pid, error)
        finally:
            if handle:
                _kernel.CloseHandle(handle)

else:

    @contextmanager
    def training_qos() -> Iterator[None]:
        yield

    def configure_training_worker(pid: int) -> None:
        del pid
