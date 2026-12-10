"""Define the U4 SocketBridge frame header and its wire constants."""

from __future__ import annotations

import struct
from dataclasses import dataclass
from uuid import UUID

from ...errors import BridgeProtocolError
from . import _protocol_generated as _proto

MAGIC = _proto.MAGIC
PROTOCOL = _proto.PROTOCOL
HEADER_SIZE = _proto.HEADER_SIZE
MAX_CONTROL_PAYLOAD_BYTES = _proto.MAX_CONTROL_PAYLOAD_BYTES
MAX_DATA_PAYLOAD_BYTES = _proto.MAX_DATA_PAYLOAD_BYTES

HELLO = _proto.HELLO
INITIALIZE = _proto.INITIALIZE
INITIAL_STATE = _proto.INITIAL_STATE
READY = _proto.READY
SHUTDOWN = _proto.SHUTDOWN
ERROR = _proto.ERROR
STEP = _proto.STEP
RESET = _proto.RESET
EVENT = _proto.EVENT

REQUEST = _proto.REQUEST
RESPONSE = _proto.RESPONSE
ERROR_FLAG = _proto.ERROR_FLAG
MORE_FRAMES = _proto.MORE_FRAMES
KNOWN_FLAGS = _proto.KNOWN_FLAGS
CONTROL_MESSAGES = _proto.CONTROL_MESSAGES
KNOWN_MESSAGES = _proto.KNOWN_MESSAGES
BridgeErrorCode = _proto.BridgeErrorCode

HEADER = struct.Struct(">IHHHHIQ16sQ")


@dataclass(frozen=True, slots=True)
class FrameHeader:
    """Represent one U4 48-byte frame header.

    Attributes:
        major: Protocol major version encoded in the frame.
        minor: Protocol minor version encoded in the frame.
        message: Message kind such as Hello, Step, Reset, or Error.
        flags: Exactly one request/response direction plus optional error or
            continuation flags.
        payload_length: Number of bytes following this header.
        sequence: Request/response correlation sequence.
        session: UUID identifying the Bridge session.
        layout_id: Binary layout identity for data-plane frames, or zero for
            control frames.
    """

    major: int
    minor: int
    message: int
    flags: int
    payload_length: int
    sequence: int
    session: UUID
    layout_id: int = 0

    def pack(self) -> bytes:
        """Pack this typed header into its wire representation.

        Returns:
            Exactly 48 big-endian header bytes. Field validity is checked when
            the peer or ``unpack`` validates the resulting envelope.
        """

        return HEADER.pack(
            MAGIC,
            self.major,
            self.minor,
            self.message,
            self.flags,
            self.payload_length,
            self.sequence,
            self.session.bytes,
            self.layout_id,
        )

    @classmethod
    def unpack(cls, data: bytes) -> FrameHeader:
        """Decode and boundary-check one received 48-byte header.

        Args:
            data: Exactly one received 48-byte frame header.

        Returns:
            A typed header after magic, flags, message, and payload-limit checks.

        Raises:
            BridgeProtocolError: If the size, magic, direction/error flags, or
                payload length violates the frozen frame contract.
        """

        if len(data) != HEADER_SIZE:
            raise BridgeProtocolError("header must be exactly 48 bytes", code="HEADER_SIZE")
        magic, major, minor, message, flags, length, sequence, session, layout_id = HEADER.unpack(data)
        if magic != MAGIC:
            raise BridgeProtocolError("frame magic mismatch", code="MAGIC_MISMATCH")
        if flags & ~KNOWN_FLAGS:
            raise BridgeProtocolError("unknown frame flags", code="FLAGS_UNKNOWN")
        if (flags & (REQUEST | RESPONSE)) not in (REQUEST, RESPONSE):
            raise BridgeProtocolError("exactly one direction flag is required", code="FLAGS_DIRECTION")
        if message == ERROR and (flags & (RESPONSE | ERROR_FLAG)) != (RESPONSE | ERROR_FLAG):
            raise BridgeProtocolError("Error frame must be an Error response", code="FLAGS_ERROR_FRAME")
        if message != ERROR and flags & ERROR_FLAG:
            raise BridgeProtocolError("only Error frames may set the error flag", code="FLAGS_ERROR_FLAG")
        if length > MAX_DATA_PAYLOAD_BYTES:
            raise BridgeProtocolError("payload exceeds the data limit", code="PAYLOAD_TOO_LARGE")
        return cls(major, minor, message, flags, length, sequence, UUID(bytes=session), layout_id)


__all__ = [
    "BridgeErrorCode",
    "CONTROL_MESSAGES",
    "ERROR",
    "ERROR_FLAG",
    "EVENT",
    "FrameHeader",
    "HEADER",
    "HEADER_SIZE",
    "HELLO",
    "INITIALIZE",
    "INITIAL_STATE",
    "KNOWN_FLAGS",
    "KNOWN_MESSAGES",
    "MAGIC",
    "MAX_CONTROL_PAYLOAD_BYTES",
    "MAX_DATA_PAYLOAD_BYTES",
    "MORE_FRAMES",
    "PROTOCOL",
    "READY",
    "REQUEST",
    "RESET",
    "RESPONSE",
    "SHUTDOWN",
    "STEP",
]
