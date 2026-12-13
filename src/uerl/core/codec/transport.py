"""Provide the byte-transport layer for the synchronous U4 Bridge session.

This module owns the transport abstraction and its TCP implementation. It has no
dependency on the Bridge protocol state machine; the session drives it through
the public ``Transport`` surface only.
"""

from __future__ import annotations

import socket
import time
from contextlib import suppress
from typing import Protocol, runtime_checkable


class Transport(Protocol):
    """Provide the byte operations required by the synchronous client.

    Implementations must preserve byte order and surface ambiguous transport
    failures to the owning session; the session does not retry an in-flight
    request.
    """

    def sendall(self, data: bytes) -> None:
        pass

    def recv(self, length: int) -> bytes:
        pass

    def close(self) -> None:
        pass


class BridgeTransportFactory(Protocol):
    """Create a connected transport for the session."""

    def __call__(self, host: str, port: int, timeout_s: float) -> Transport:
        pass


class SocketTransport:
    """Adapt one TCP socket to the Bridge transport protocol."""

    def __init__(self, sock: socket.socket) -> None:
        self._socket = sock

    @classmethod
    def connect(
        cls,
        host: str,
        port: int,
        timeout_s: float,
        *,
        request_timeout_s: float | None = None,
    ) -> SocketTransport:
        sock = socket.create_connection((host, port), timeout=timeout_s)
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.settimeout(timeout_s if request_timeout_s is None else request_timeout_s)
        return cls(sock)

    def sendall(self, data: bytes) -> None:
        self._socket.sendall(data)

    def recv(self, length: int) -> bytes:
        return self._socket.recv(length)

    def close(self) -> None:
        with suppress(OSError):
            self._socket.shutdown(socket.SHUT_RDWR)
        self._socket.close()

    def set_deadline(self, deadline: float) -> None:
        self._socket.settimeout(max(0.0, deadline - time.monotonic()))


def connect_socket_with_deadline(
    host: str,
    port: int,
    connect_timeout_s: float,
    request_timeout_s: float,
) -> SocketTransport:
    deadline = time.monotonic() + connect_timeout_s
    last_error: OSError | None = None
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            if last_error is not None:
                raise last_error
            raise TimeoutError("SocketBridge connection deadline expired")
        try:
            return SocketTransport.connect(
                host,
                port,
                remaining,
                request_timeout_s=request_timeout_s,
            )
        except OSError as exc:
            last_error = exc
            time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))


def default_transport_factory(request_timeout_s: float) -> BridgeTransportFactory:
    return lambda host, port, timeout_s: connect_socket_with_deadline(
        host,
        port,
        timeout_s,
        request_timeout_s,
    )


@runtime_checkable
class DeadlineTransport(Protocol):
    """Optional transport capability supporting absolute exchange deadlines."""

    def set_deadline(self, deadline: float) -> None: ...


def apply_transport_deadline(transport: Transport, deadline: float) -> None:
    if isinstance(transport, DeadlineTransport):
        transport.set_deadline(deadline)
