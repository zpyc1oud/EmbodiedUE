"""Exhaustive state-space model check and live fault verification for SocketBridgeSession."""

from __future__ import annotations

from collections import deque

import pytest

from scripts.generate_state_chart import (
    REPO_ROOT,
    SESSION_TRANSITIONS,
    TERMINAL_STATES,
)
from scripts.generate_state_chart import (
    main as state_chart_main,
)
from uerl.core.codec.protocol_types import BridgeState
from uerl.core.codec.session import SocketBridgeSession
from uerl.core.codec.transport import Transport
from uerl.errors import SessionError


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
            next_open = False if tr.closes_transport else True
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

    def _state() -> BridgeState:
        return session.state

    assert _state() == BridgeState.DISCONNECTED

    with pytest.raises(SessionError):
        session.connect()

    assert _state() == BridgeState.FAILED
    assert transport.closed is True

    with pytest.raises(SessionError):
        session.connect()
    assert _state() == BridgeState.FAILED


def test_real_session_close_from_disconnected_is_absorbing() -> None:
    session = SocketBridgeSession("127.0.0.1", 0)
    session.close()
    assert session.state == BridgeState.CLOSED
    with pytest.raises(SessionError):
        session.connect()
    assert session.state == BridgeState.CLOSED


def test_checked_in_session_state_chart_is_up_to_date() -> None:
    assert state_chart_main(["--output", str(REPO_ROOT / "docs/session-state-chart.md"), "--check"]) == 0
