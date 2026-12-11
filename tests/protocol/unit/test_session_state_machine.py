"""Verify SocketBridgeSession lifecycle transitions, state invariants, and absorbing failures."""

from __future__ import annotations

from collections import deque

import pytest

from scripts.generate_state_chart import (
    SESSION_TRANSITIONS,
    TERMINAL_STATES,
)
from uerl.core.codec.frames import HEADER_SIZE, HELLO, RESPONSE, FrameHeader
from uerl.core.codec.json import canonical_json
from uerl.core.codec.protocol_types import BridgeState
from uerl.core.codec.session import SocketBridgeSession
from uerl.core.codec.transport import Transport
from uerl.errors import BridgeProtocolError, SessionError


def _state(session: SocketBridgeSession) -> BridgeState:
    return session.state


class _FaultyTransport:
    """Minimal in-memory Transport that records close() calls and injects OSError."""

    def __init__(self, *, fail_on_send: bool = False, fail_on_recv: bool = False) -> None:
        self.closed = False
        self._fail_on_send = fail_on_send
        self._fail_on_recv = fail_on_recv

    def sendall(self, data: bytes) -> None:
        del data
        if self._fail_on_send:
            raise OSError("injected send fault")

    def recv(self, length: int) -> bytes:
        del length
        if self._fail_on_recv:
            raise TimeoutError("injected recv timeout")
        return b""

    def close(self) -> None:
        self.closed = True


class _HelloResponderTransport:
    """In-memory Transport that answers Hello with a configured protocol version."""

    def __init__(self, *, response_major: int = 2, response_minor: int = 0) -> None:
        self.closed = False
        self._major = response_major
        self._minor = response_minor
        self._rx = bytearray()

    def sendall(self, data: bytes) -> None:
        req = FrameHeader.unpack(data[:HEADER_SIZE])
        if req.message == HELLO:
            body = canonical_json(
                {
                    "selected_protocol": {"major": self._major, "minor": self._minor},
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
            )
            header = FrameHeader(self._major, self._minor, HELLO, RESPONSE, len(body), req.sequence, req.session)
            self._rx.extend(header.pack() + body)

    def recv(self, length: int) -> bytes:
        chunk = bytes(self._rx[:length])
        del self._rx[:length]
        return chunk

    def close(self) -> None:
        self.closed = True


def test_session_state_space_model_invariants() -> None:
    """BFS over all reachable (BridgeState, transport_open) states checks TLA+-style safety invariants."""

    for tr in SESSION_TRANSITIONS:
        assert tr.source not in TERMINAL_STATES, f"Terminal state {tr.source} must not transition via {tr.event}"

    start = (BridgeState.DISCONNECTED, False)
    visited: set[tuple[BridgeState, bool]] = {start}
    queue: deque[tuple[BridgeState, bool]] = deque([start])

    while queue:
        state, transport_open = queue.popleft()
        if state in TERMINAL_STATES or state == BridgeState.DISCONNECTED:
            assert not transport_open, f"Transport leaked in state {state}"
        if state in {BridgeState.CONNECTED, BridgeState.INITIALIZED, BridgeState.READY}:
            assert transport_open, f"Active state {state} missing transport"

        for tr in SESSION_TRANSITIONS:
            if tr.source != state:
                continue
            next_open = not tr.closes_transport
            nxt = (tr.target, next_open)
            if nxt not in visited:
                visited.add(nxt)
                queue.append(nxt)

    reached_states = {state for state, _ in visited}
    assert reached_states == set(BridgeState), f"Unreachable BridgeStates: {set(BridgeState) - reached_states}"


def test_real_session_fault_transitions_to_absorbing_failed_and_closes_transport() -> None:
    """A transport fault during connect must transition to FAILED, close transport, and reject reuse."""

    transport = _FaultyTransport(fail_on_send=True)

    def _factory(host: str, port: int, timeout_s: float) -> Transport:
        del host, port, timeout_s
        return transport

    session = SocketBridgeSession("127.0.0.1", 0, transport_factory=_factory)

    assert _state(session) == BridgeState.DISCONNECTED

    with pytest.raises(SessionError):
        session.connect()

    assert _state(session) == BridgeState.FAILED
    assert transport.closed is True

    with pytest.raises(SessionError):
        session.connect()
    assert _state(session) == BridgeState.FAILED


def test_real_session_close_from_disconnected_is_absorbing() -> None:
    session = SocketBridgeSession("127.0.0.1", 0)
    session.close()
    assert _state(session) == BridgeState.CLOSED
    with pytest.raises(SessionError):
        session.connect()
    assert _state(session) == BridgeState.CLOSED


def test_real_session_connect_close_and_protocol_rejection_invariants() -> None:
    """Real SocketBridgeSession transitions DISCONNECTED->CONNECTED->CLOSED and rejects bad versions."""

    good_transport = _HelloResponderTransport(response_major=2, response_minor=0)
    session = SocketBridgeSession(
        "127.0.0.1",
        0,
        transport_factory=lambda _h, _p, _t: good_transport,
    )
    hello = session.connect()
    assert hello["selected_protocol"] == {"major": 2, "minor": 0}
    assert _state(session) == BridgeState.CONNECTED
    assert good_transport.closed is False

    session.close()
    assert _state(session) == BridgeState.CLOSED
    assert good_transport.closed is True

    # Calling initialize() before describe() must fail with STATE_VIOLATION and absorb into FAILED.
    out_of_order_transport = _HelloResponderTransport(response_major=2, response_minor=0)
    out_of_order_session = SocketBridgeSession(
        "127.0.0.1",
        0,
        transport_factory=lambda _h, _p, _t: out_of_order_transport,
    )
    out_of_order_session.connect()
    with pytest.raises(BridgeProtocolError) as out_of_order_exc:
        out_of_order_session.initialize({})
    assert out_of_order_exc.value.code == "STATE_VIOLATION"
    assert _state(out_of_order_session) == BridgeState.FAILED
    assert out_of_order_transport.closed is True
    out_of_order_session.close()
    assert _state(out_of_order_session) == BridgeState.FAILED

    bad_transport = _HelloResponderTransport(response_major=99, response_minor=0)
    bad_session = SocketBridgeSession(
        "127.0.0.1",
        0,
        transport_factory=lambda _h, _p, _t: bad_transport,
    )
    with pytest.raises(BridgeProtocolError) as bad_ver_exc:
        bad_session.connect()
    assert bad_ver_exc.value.code == "VERSION_UNSUPPORTED"
    assert _state(bad_session) == BridgeState.FAILED
    assert bad_transport.closed is True
