"""Deterministic property-based invariant tests for the U4 wire codec."""

from __future__ import annotations

import json
import math
import random
from uuid import UUID

import pytest

from uerl.core.codec import (
    HEADER_SIZE,
    HELLO,
    REQUEST,
    RESET,
    RESPONSE,
    STEP,
    BridgeProtocolError,
    FrameHeader,
    canonical_json,
    sha256_json,
    strict_loads,
)

_VALID_MESSAGES = (HELLO, RESET, STEP)
_VALID_FLAGS = (REQUEST, RESPONSE)


def test_frame_header_pack_unpack_roundtrip_property() -> None:
    """Any valid FrameHeader must survive pack->unpack identically and reject corruption."""

    rng = random.Random(20261208)
    for _ in range(200):
        header = FrameHeader(
            major=2,
            minor=0,
            message=rng.choice(_VALID_MESSAGES),
            flags=rng.choice(_VALID_FLAGS),
            payload_length=rng.randint(0, 1 << 24),
            sequence=rng.randint(0, (1 << 64) - 1),
            session=UUID(int=rng.getrandbits(128)),
            layout_id=rng.randint(0, (1 << 64) - 1),
        )
        raw = header.pack()
        assert len(raw) == HEADER_SIZE
        assert FrameHeader.unpack(raw) == header

        # Truncation must always fail deterministically.
        cut = rng.randint(0, HEADER_SIZE - 1)
        with pytest.raises(BridgeProtocolError):
            FrameHeader.unpack(raw[:cut])

        # Flipping a magic byte must always fail deterministically.
        bad = bytearray(raw)
        bad[rng.randint(0, 3)] ^= 0xFF
        with pytest.raises(BridgeProtocolError):
            FrameHeader.unpack(bytes(bad))


def test_canonical_json_key_order_invariance_and_strict_roundtrip_property() -> None:
    """Shuffling object keys must preserve canonical bytes and SHA-256 across random payloads."""

    rng = random.Random(20261209)
    keys = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta"]
    for _ in range(200):
        subset = rng.sample(keys, k=rng.randint(1, len(keys)))
        values: dict[str, object] = {}
        for k in subset:
            kind = rng.randint(0, 4)
            if kind == 0:
                values[k] = rng.randint(-(1 << 50), 1 << 50)
            elif kind == 1:
                val = rng.uniform(-1e6, 1e6)
                values[k] = round(val, 6)
            elif kind == 2:
                values[k] = rng.choice([True, False, None])
            elif kind == 3:
                values[k] = f"v_{rng.randint(0, 9999)}"
            else:
                values[k] = [round(rng.uniform(-10.0, 10.0), 4) for _ in range(rng.randint(0, 5))]

        shuffled_keys = list(subset)
        rng.shuffle(shuffled_keys)
        shuffled = {k: values[k] for k in shuffled_keys}

        canon_a = canonical_json(values)
        canon_b = canonical_json(shuffled)
        assert canon_a == canon_b
        assert sha256_json(values) == sha256_json(shuffled)
        assert strict_loads(canon_a) == values


def test_strict_loads_rejects_non_finite_and_unsafe_integers_property() -> None:
    """Non-finite floats and JS-unsafe integers must never pass strict_loads."""

    rng = random.Random(20261210)
    for bad_token in ("NaN", "Infinity", "-Infinity"):
        with pytest.raises(BridgeProtocolError, match="non-finite"):
            strict_loads(f'{{"x": {bad_token}}}'.encode())

    for _ in range(50):
        unsafe_int = (1 << 53) + rng.randint(0, 1 << 20)
        sign = rng.choice((-1, 1))
        payload = json.dumps({"n": sign * unsafe_int}).encode("utf-8")
        with pytest.raises(BridgeProtocolError, match="interoperable"):
            strict_loads(payload)

    assert math.isfinite(1.0)
