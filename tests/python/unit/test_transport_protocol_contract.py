"""Verify cross-language JCS mixed-case vector and SocketBridgeSession state transitions."""

from __future__ import annotations

from typing import Any
from uuid import UUID

import pytest

from scripts import generate_state_chart
from uerl.core.codec import (
    EVENT,
    HEADER_SIZE,
    HELLO,
    INITIAL_STATE,
    INITIALIZE,
    MORE_FRAMES,
    PROTOCOL,
    READY,
    RESET,
    RESPONSE,
    SHUTDOWN,
    STEP,
    BridgeProtocolError,
    BridgeState,
    FrameHeader,
    SocketBridgeSession,
    canonical_json,
    sha256_json,
)
from uerl.core.codec.session import SESSION_TRANSITIONS, TERMINAL_STATES, StateTransition
from uerl.errors import SessionError

MIXED_CASE_GOLDEN_SHA256 = "4e37ea935b466ff504588cbec40a5f03155f4699727d58bc43dd4fef9d7c2324"
_SESSION_ID = UUID("00112233-4455-4677-8899-aabbccddeeff")

_TOPOLOGY = {
    "body_names": ["cart", "pole"],
    "body_motion_types": ["simulated", "simulated"],
    "root_body_index": 0,
    "fixed_base": False,
    "joints": [
        {
            "name": "pole_joint",
            "parent_body_index": 0,
            "child_body_index": 1,
            "degrees_of_freedom": 1,
            "coordinate": "twist",
            "coordinate_type": "revolute",
            "unit": "rad",
            "default_position": 0.0,
            "lower_limit": -3.14,
            "upper_limit": 3.14,
            "child_frame": {"position_metres": [0.0, 0.0, 0.0], "rotation_xyzw": [0.0, 0.0, 0.0, 1.0]},
            "parent_frame": {"position_metres": [0.0, 0.0, 0.0], "rotation_xyzw": [0.0, 0.0, 0.0, 1.0]},
        }
    ],
}


def _empty_layout(kind: str) -> dict[str, Any]:
    descriptor: dict[str, Any] = {
        "layout_kind": kind,
        "byte_order": "little",
        "alignment": 8,
        "payload_length": 0,
        "layout_id": "",
        "layout_hash": "",
        "segments": [],
    }
    hash_input = {
        "protocol_version": {"major": PROTOCOL[0], "minor": PROTOCOL[1]},
        "layout_kind": kind,
        "batch_size": 1,
        "byte_order": "little",
        "alignment": 8,
        "ordered_segments": [],
    }
    descriptor["layout_hash"] = sha256_json(hash_input)
    descriptor["layout_id"] = descriptor["layout_hash"][:16]
    return descriptor


_LAYOUTS = {
    kind: _empty_layout(kind)
    for kind in ("initial_state", "step_action", "step_result", "reset_request", "reset_result")
}


class _ScriptedTransport:
    """In-memory Transport that replies to valid U4 requests or injects a fault on demand."""

    def __init__(self) -> None:
        self.closed = False
        self.inject_timeout = False
        self._rx = bytearray()

    def _push(self, message: int, sequence: int, payload: bytes, *, flags: int = RESPONSE, layout_id: int = 0) -> None:
        header = FrameHeader(
            PROTOCOL[0],
            PROTOCOL[1],
            message,
            flags,
            len(payload),
            sequence,
            _SESSION_ID,
            layout_id,
        )
        self._rx.extend(header.pack() + payload)

    def sendall(self, data: bytes) -> None:
        if self.inject_timeout:
            raise TimeoutError("injected transport timeout")
        req = FrameHeader.unpack(data[:HEADER_SIZE])
        if req.message == HELLO:
            self._push(
                HELLO, req.sequence, canonical_json({"selected_protocol": {"major": PROTOCOL[0], "minor": PROTOCOL[1]}})
            )
            return
        if req.message == INITIALIZE:
            effective_cfg = {
                "num_slots": 1,
                "physics_dt": 1.0 / 60.0,
                "decimation": [1, 1],
                "world_map": "/Engine/Maps/Entry",
            }
            base = {
                "selected_protocol": {"major": PROTOCOL[0], "minor": PROTOCOL[1]},
                "build_identity": {},
                "effective_worker_config": effective_cfg,
                "effective_worker_config_hash": sha256_json(effective_cfg),
                "available_state_schema": [],
                "available_action_schema": [],
                "topology": _TOPOLOGY,
                "seed_derivation_version": "test-v1",
            }
            if b'"phase":"describe"' in data[HEADER_SIZE:]:
                self._push(INITIALIZE, req.sequence, canonical_json({**base, "phase": "describe"}))
            else:
                commit = {
                    **base,
                    "phase": "commit",
                    "selected_schemas": {"state_schema_hash": "0" * 64, "action_schema_hash": "0" * 64},
                    "layouts": list(_LAYOUTS.values()),
                }
                self._push(INITIALIZE, req.sequence, canonical_json(commit), flags=RESPONSE | MORE_FRAMES)
                self._push(
                    INITIAL_STATE,
                    req.sequence,
                    b"",
                    layout_id=int(str(_LAYOUTS["initial_state"]["layout_id"]), 16),
                )
            return
        if req.message == READY:
            self._push(READY, req.sequence, canonical_json({"ready": True}))
        elif req.message == STEP:
            self._push(STEP, req.sequence, b"", layout_id=int(str(_LAYOUTS["step_result"]["layout_id"]), 16))
        elif req.message == RESET:
            self._push(RESET, req.sequence, b"", layout_id=int(str(_LAYOUTS["reset_result"]["layout_id"]), 16))
        elif req.message == EVENT:
            self._push(EVENT, req.sequence, canonical_json({"applied": True}))
        elif req.message == SHUTDOWN:
            self._push(SHUTDOWN, req.sequence, canonical_json({"final_step_count": "0"}))

    def recv(self, length: int) -> bytes:
        chunk = bytes(self._rx[:length])
        del self._rx[:length]
        return chunk

    def close(self) -> None:
        self.closed = True


def _session_in_state(target: BridgeState) -> tuple[SocketBridgeSession, _ScriptedTransport]:
    transport = _ScriptedTransport()
    session = SocketBridgeSession(
        "127.0.0.1",
        0,
        session_id=_SESSION_ID,
        transport_factory=lambda _h, _p, _t: transport,
    )
    req: dict[str, Any] = {"state_requirements": [], "action_schema": []}
    if target is BridgeState.DISCONNECTED:
        return session, transport
    session.connect()
    if target is BridgeState.CONNECTED:
        return session, transport
    session.describe(req)
    session.initialize(req)
    if target is BridgeState.INITIALIZED:
        return session, transport
    session.acknowledge_ready("0" * 64)
    if target is BridgeState.READY:
        return session, transport
    raise AssertionError(f"Unsupported setup state: {target}")


def _trigger_transition(session: SocketBridgeSession, transport: _ScriptedTransport, tr: StateTransition) -> None:
    req: dict[str, Any] = {"state_requirements": [], "action_schema": []}
    if tr.event == "connect_ok":
        session.connect()
    elif tr.event == "connect_fault":
        transport.inject_timeout = True
        with pytest.raises(SessionError):
            session.connect()
    elif tr.event == "describe_ok":
        session.describe(req)
    elif tr.event == "initialize_ok":
        session.describe(req)
        session.initialize(req)
    elif tr.event == "acknowledge_ready_ok":
        session.acknowledge_ready("0" * 64)
    elif tr.event == "step_ok":
        session.step(int(str(_LAYOUTS["step_action"]["layout_id"]), 16), b"")
    elif tr.event == "reset_ok":
        session.reset(int(str(_LAYOUTS["reset_request"]["layout_id"]), 16), b"")
    elif tr.event == "event_ok":
        session.event({"kind": "root_push"})
    elif tr.event == "fault_or_timeout":
        transport.inject_timeout = True
        with pytest.raises(SessionError):
            session.shutdown("fault-probe")
    elif tr.event == "shutdown_ok":
        session.shutdown("done")
    elif tr.event == "close":
        session.close()
    else:
        raise AssertionError(f"Unhandled transition event in test table: {tr.event}")


def test_mixed_case_canonical_json_matches_cpp_golden() -> None:
    """Mixed-case object keys must sort by UTF-16 code units matching C++ UERLJson."""

    payload = {"b": 1, "A": 2, "a": 3}
    assert canonical_json(payload) == b'{"A":2,"a":3,"b":1}'
    assert sha256_json(payload) == MIXED_CASE_GOLDEN_SHA256


def test_state_chart_imports_authoritative_table_from_session() -> None:
    """generate_state_chart must reuse session.py's single authoritative transition table."""

    assert generate_state_chart.SESSION_TRANSITIONS is SESSION_TRANSITIONS
    assert generate_state_chart.TERMINAL_STATES is TERMINAL_STATES


@pytest.mark.parametrize("transition", SESSION_TRANSITIONS, ids=lambda tr: f"{tr.source.value}__{tr.event}")
def test_exported_transition_matches_socket_bridge_session_runtime(transition: StateTransition) -> None:
    """Every exported transition in SESSION_TRANSITIONS must match SocketBridgeSession runtime behavior."""

    session, transport = _session_in_state(transition.source)
    assert session.state is transition.source

    _trigger_transition(session, transport, transition)

    assert session.state is transition.target
    if transition.source is BridgeState.DISCONNECTED and transition.event == "close":
        assert transport.closed is False
    else:
        assert transport.closed is transition.closes_transport


def test_acknowledge_ready_reports_prior_state_and_closed_is_strictly_absorbing() -> None:
    """Invalid Ready reports the prior state, and CLOSED never transitions to FAILED."""

    session, transport = _session_in_state(BridgeState.READY)
    with pytest.raises(SessionError, match="Ready is not valid in state ready"):
        session.acknowledge_ready("0" * 64)
    assert session.state is BridgeState.FAILED
    assert transport.closed is True

    closed_session, closed_transport = _session_in_state(BridgeState.CONNECTED)
    closed_session.close()
    assert closed_session.state is BridgeState.CLOSED
    assert closed_transport.closed is True

    with pytest.raises(SessionError, match="Ready is not valid in state closed"):
        closed_session.acknowledge_ready("0" * 64)
    assert closed_session.state is BridgeState.CLOSED

    with pytest.raises(BridgeProtocolError, match="Describe is not valid in state closed"):
        closed_session.describe({"state_requirements": [], "action_schema": []})
    assert closed_session.state is BridgeState.CLOSED

    with pytest.raises(BridgeProtocolError, match="Initialize is not valid in state closed"):
        closed_session.initialize({"state_requirements": [], "action_schema": []})
    assert closed_session.state is BridgeState.CLOSED
