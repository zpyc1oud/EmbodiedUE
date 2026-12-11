"""Verify real SocketBridgeSession TCP fragmentation handling and connection deadlines."""

from __future__ import annotations

import socket
import threading
import time

import pytest

from uerl.core.codec.frames import HEADER_SIZE, HELLO, RESPONSE, FrameHeader
from uerl.core.codec.json import canonical_json, strict_loads
from uerl.core.codec.protocol_types import BridgeState
from uerl.core.codec.session import SocketBridgeSession
from uerl.errors import SessionError


def _state(session: SocketBridgeSession) -> BridgeState:
    return session.state


def _recv_exact(connection: socket.socket, length: int) -> bytes:
    result = bytearray()
    while len(result) < length:
        chunk = connection.recv(length - len(result))
        if not chunk:
            raise ConnectionError("client disconnected")
        result.extend(chunk)
    return bytes(result)


def test_ac_u4_005_fragmented_hello_response_is_reassembled() -> None:
    """Exercise real SocketBridgeSession reassembling a Hello frame split into 3-byte TCP writes."""

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(5.0)
    port = int(listener.getsockname()[1])
    failure: list[BaseException] = []

    def serve() -> None:
        try:
            connection, _ = listener.accept()
            with connection:
                connection.settimeout(5.0)
                connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                request = FrameHeader.unpack(_recv_exact(connection, HEADER_SIZE))
                hello = strict_loads(_recv_exact(connection, request.payload_length))
                assert request.message == HELLO
                assert hello["supported_protocols"][0]["major"] == 2
                response = {
                    "selected_protocol": {"major": 2, "minor": 0},
                    "build_identity": {
                        "ue_version": "test",
                        "project_version": "test",
                        "plugin_version": "test",
                        "build_id": "test",
                    },
                    "capabilities": {"socket_data_plane": True},
                    "limits": {
                        "max_control_payload_bytes": 1048576,
                        "max_data_payload_bytes": 67108864,
                        "max_slots": 65536,
                    },
                }
                payload = canonical_json(response)
                header = FrameHeader(2, 0, HELLO, RESPONSE, len(payload), request.sequence, request.session)
                frame = header.pack() + payload
                for offset in range(0, len(frame), 3):
                    connection.sendall(frame[offset : offset + 3])
        except BaseException as exc:
            failure.append(exc)
        finally:
            listener.close()

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    session = SocketBridgeSession("127.0.0.1", port, connect_timeout_s=5.0, request_timeout_s=5.0)
    try:
        response = session.connect()
        assert response["capabilities"]["socket_data_plane"] is True
        assert _state(session) == BridgeState.CONNECTED
    finally:
        session.close()
        listener.close()
        thread.join(timeout=6.0)

    assert _state(session) == BridgeState.CLOSED
    assert not thread.is_alive()
    assert not failure


def test_socket_session_connection_attempt_uses_remaining_deadline(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Real SocketBridgeSession uses remaining startup budget across OS connect retries."""

    now = [0.0]
    timeouts: list[float] = []

    def fail_connection(address: tuple[str, int], *, timeout: float) -> socket.socket:
        assert address == ("127.0.0.1", 1)
        timeouts.append(timeout)
        now[0] += 0.8 if len(timeouts) == 1 else timeout
        raise TimeoutError("controlled OS connection failure")

    def advance_clock(duration: float) -> None:
        now[0] += duration

    monkeypatch.setattr(time, "monotonic", lambda: now[0])
    monkeypatch.setattr(time, "sleep", advance_clock)
    monkeypatch.setattr(socket, "create_connection", fail_connection)

    session = SocketBridgeSession("127.0.0.1", 1, connect_timeout_s=1.0, request_timeout_s=1.0)
    with pytest.raises(SessionError, match="SocketBridge connection failed"):
        session.connect()
    assert timeouts == pytest.approx([1.0, 0.15])
    assert now[0] == pytest.approx(1.0)
    assert _state(session) == BridgeState.FAILED
