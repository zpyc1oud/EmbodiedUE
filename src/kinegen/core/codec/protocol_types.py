"""Typed U4 Bridge lifecycle enums, initialization results, and protocol interface."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from enum import StrEnum
from typing import Any, Protocol, cast

from ..config.robot import RobotTopology
from .frames import FrameHeader


class BridgeState(StrEnum):
    """Describe the externally visible lifecycle state of a Bridge session."""

    DISCONNECTED = "disconnected"
    CONNECTED = "connected"
    INITIALIZED = "initialized"
    READY = "ready"
    FAILED = "failed"
    CLOSED = "closed"


@dataclass(frozen=True, slots=True)
class InitializeResult:
    """Return the JSON negotiation and optional InitialState frame."""

    response: dict[str, Any]
    initial_header: FrameHeader
    initial_payload: bytes

    @property
    def topology(self) -> RobotTopology:
        return RobotTopology.from_response(cast(Mapping[str, object], self.response["topology"]))


@dataclass(frozen=True, slots=True)
class InitializeDescription:
    """Return the reflected Worker contract before Task schema commit."""

    response: dict[str, Any]

    @property
    def topology(self) -> RobotTopology:
        return RobotTopology.from_response(cast(Mapping[str, object], self.response["topology"]))


class IBridgeSession(Protocol):
    """Define the synchronous, single-request protocol surface consumed by KineGenSession.

    Calls are lifecycle-ordered and only one request may be in flight. A timeout,
    protocol error, or ambiguous transport failure invalidates the session; the
    implementation must not retry or resend that request.
    """

    @property
    def last_step_timing(self) -> Mapping[str, float]: ...

    @property
    def last_reset_timing(self) -> Mapping[str, float]: ...

    def connect(self) -> dict[str, Any]: ...

    def initialize(self, request: dict[str, Any]) -> InitializeResult: ...

    def describe(self, request: dict[str, Any]) -> InitializeDescription: ...

    def acknowledge_ready(self, manifest_hash: str) -> dict[str, Any]: ...

    def step(self, layout_id: int, payload: bytes) -> tuple[FrameHeader, bytes]: ...

    def reset(self, layout_id: int, payload: bytes) -> tuple[FrameHeader, bytes]: ...

    def event(self, request: Mapping[str, Any]) -> dict[str, Any]: ...

    def shutdown(self, reason: str) -> dict[str, Any]: ...

    def close(self) -> None: ...
