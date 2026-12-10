"""Wire layout validation and compiled transfer plans for UERLSessionAdapter."""

from __future__ import annotations

import contextlib
from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any

import numpy as np
import torch

from ...core.codec import Layout, Segment
from ...core.config.robot import RobotSpec
from ...core.direct.types import SessionSchema
from ...errors import SessionError

NUMPY_DTYPES: dict[str, np.dtype[Any]] = {
    "float32": np.dtype("<f4"),
    "int32": np.dtype("<i4"),
    "uint8": np.dtype("u1"),
    "uint16": np.dtype("<u2"),
    "uint64": np.dtype("<u8"),
}


@dataclass(frozen=True, slots=True)
class FieldPlan:
    """Pre-resolved binary slice specification for zero-lookup batch encode/decode."""

    name: str
    offset: int
    byte_length: int
    dtype: Any
    shape: tuple[int, ...]


@dataclass(frozen=True, slots=True)
class TransferPlans:
    """Compiled decode/encode field plans for one committed layout set."""

    state_decode: dict[str, tuple[FieldPlan, ...]]
    meta_decode: dict[str, dict[str, FieldPlan]]
    step_encode: tuple[FieldPlan, ...]
    step_encode_payload_length: int


def field_plan(segment: Segment) -> FieldPlan:
    """Resolve wire slice metadata once for a negotiated Segment."""

    return FieldPlan(
        name=segment.name,
        offset=segment.offset,
        byte_length=segment.byte_length,
        dtype=NUMPY_DTYPES[segment.dtype],
        shape=segment.shape,
    )


def trusted_layout(descriptor: Mapping[str, Any]) -> Layout:
    """Build a Layout from the validated Initialize response."""

    segments = tuple(
        Segment(
            str(item["name"]),
            str(item["dtype"]),
            tuple(int(dim) for dim in item["shape"]),
            int(item["offset"]),
            int(item["byte_length"]),
        )
        for item in descriptor["segments"]
    )
    return Layout(
        kind=str(descriptor["layout_kind"]),
        payload_length=int(descriptor["payload_length"]),
        layout_id=int(str(descriptor["layout_id"]), 16),
        layout_hash=str(descriptor["layout_hash"]),
        segments=segments,
    )


def descriptor_shape(descriptor: Mapping[str, Any], num_slots: int) -> tuple[int, ...]:
    """Return the negotiated wire shape for one Task descriptor."""

    return (num_slots, *(int(dim) for dim in descriptor["shape"]))


def require_segment(layout: Layout, name: str, dtype: str, shape: tuple[int, ...]) -> Segment:
    """Require one protocol segment with the exact negotiated dtype and shape."""

    try:
        segment = layout.segment(name)
    except StopIteration as exc:
        raise SessionError(f"{layout.kind} layout is missing required segment {name}") from exc
    if segment.dtype != dtype or segment.shape != shape:
        raise SessionError(f"{layout.kind} segment {name} does not match the typed schema")
    return segment


def compile_transfer_plans(
    layouts: Mapping[str, Layout],
    schema: SessionSchema,
) -> TransferPlans:
    """Pre-resolve offsets, shapes, and NumPy dtypes once per committed layout set."""

    state_names = [str(descriptor["name"]) for descriptor in schema.state_requirements]
    state_decode: dict[str, tuple[FieldPlan, ...]] = {}
    meta_decode: dict[str, dict[str, FieldPlan]] = {}
    for kind in ("initial_state", "step_result", "reset_result"):
        layout = layouts[kind]
        state_decode[kind] = tuple(field_plan(layout.segment(name)) for name in state_names)
        meta: dict[str, FieldPlan] = {}
        for sys_name in (
            "system.state_valid",
            "system.slot_fault_code",
            "system.episode_index",
            "system.reset_mask",
        ):
            with contextlib.suppress(StopIteration):
                meta[sys_name] = field_plan(layout.segment(sys_name))
        meta_decode[kind] = meta
    step_action = layouts["step_action"]
    return TransferPlans(
        state_decode=state_decode,
        meta_decode=meta_decode,
        step_encode=tuple(field_plan(segment) for segment in step_action.segments),
        step_encode_payload_length=step_action.payload_length,
    )


def validate_layout_contract(
    *,
    layouts: Mapping[str, Layout],
    schema: SessionSchema,
    num_slots: int,
    terrain_enabled: bool,
    robot_spec: RobotSpec | None,
) -> None:
    """Check Task-required segments against negotiated layouts once."""

    state_segments = {
        str(descriptor["name"]): (str(descriptor["dtype"]), descriptor_shape(descriptor, num_slots))
        for descriptor in schema.state_requirements
    }
    action_segments = {
        str(descriptor["name"]): (str(descriptor["dtype"]), descriptor_shape(descriptor, num_slots))
        for descriptor in schema.action_schema
    }
    for kind in ("initial_state", "step_result", "reset_result"):
        layout = layouts[kind]
        for name, (dtype, shape) in state_segments.items():
            require_segment(layout, name, dtype, shape)
    for name, (dtype, shape) in action_segments.items():
        require_segment(layouts["step_action"], name, dtype, shape)
    require_segment(layouts["step_action"], "step_decimation", "int32", (1,))
    require_segment(layouts["initial_state"], "system.episode_index", "uint64", (num_slots,))
    if terrain_enabled:
        require_segment(layouts["reset_request"], "terrain_level", "uint16", (num_slots,))
    if robot_spec is not None and robot_spec.reset:
        require_segment(
            layouts["reset_request"],
            "robot.reset.values",
            "float32",
            (num_slots, len(robot_spec.reset)),
        )
    require_segment(layouts["step_result"], "system.state_valid", "uint8", (num_slots,))
    require_segment(layouts["step_result"], "system.slot_fault_code", "uint16", (num_slots,))
    reset_shape = ((num_slots + 7) // 8,)
    require_segment(layouts["reset_request"], "system.reset_mask", "uint8", reset_shape)
    require_segment(layouts["reset_result"], "system.reset_mask", "uint8", reset_shape)
    require_segment(layouts["reset_result"], "system.episode_index", "uint64", (num_slots,))


def encode_reset_mask(layout: Layout, reset_mask: torch.Tensor) -> bytes:
    """Pack a boolean Slot mask into the negotiated bitset segment."""

    payload = bytearray(layout.payload_length)
    segment = layout.segment("system.reset_mask")
    mask = reset_mask.detach().to(device="cpu", dtype=torch.bool).reshape(-1).numpy()
    packed = np.packbits(mask, bitorder="little")
    payload[segment.offset : segment.offset + segment.byte_length] = packed.tobytes()
    return bytes(payload)


def unpack_reset_mask(
    raw_bytes: np.ndarray[Any, Any],
    *,
    num_slots: int,
    device: torch.device,
) -> torch.Tensor:
    """Unpack and validate a worker ResetResult bitset mask."""

    unused_bits = num_slots % 8
    if unused_bits and int(raw_bytes[-1]) & ~((1 << unused_bits) - 1):
        raise SessionError("Worker ResetResult mask sets unused Slot bits")
    bits = np.unpackbits(raw_bytes, bitorder="little")
    response_mask = torch.from_numpy(bits[:num_slots].astype(bool, copy=False))
    return response_mask if device.type == "cpu" else response_mask.to(device=device)


__all__ = [
    "FieldPlan",
    "NUMPY_DTYPES",
    "TransferPlans",
    "compile_transfer_plans",
    "descriptor_shape",
    "encode_reset_mask",
    "field_plan",
    "require_segment",
    "trusted_layout",
    "unpack_reset_mask",
    "validate_layout_contract",
]
