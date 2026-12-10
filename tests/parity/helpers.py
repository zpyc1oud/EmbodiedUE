"""Shared helpers for parity tests."""

from __future__ import annotations

from collections.abc import Mapping, Sequence

import torch


def command_channels_from_layout(layout: list[dict[str, object]] | None) -> dict[str, int] | None:
    """Extract validated ``{name: width}`` command channel map from a parity case layout."""
    if layout is None:
        return None
    channels: dict[str, int] = {}
    for entry in layout:
        name = entry["name"]
        width = entry["width"]
        assert isinstance(name, str)
        assert isinstance(width, int) and width > 0
        channels[name] = width
    return channels


def flatten_command_targets(
    result: Mapping[str, torch.Tensor],
    command_fields: Sequence[str],
) -> list[float]:
    """Flatten physical command fields in the action-plan declaration order."""
    values: list[float] = []
    for name in command_fields:
        flat = result[name].detach().cpu().reshape(-1).to(dtype=torch.float32)
        values.extend(float(x) for x in flat.tolist())
    return values
