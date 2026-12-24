from __future__ import annotations

import math
from collections.abc import Mapping

import torch

from kinegen.core.direct.types import StepContext
from kinegen.errors import ConfigError


def tile_complete_mask(
    xy: torch.Tensor,
    *,
    tile_size_m: float = 8.0,
    edge_margin_m: float = 0.0,
) -> torch.Tensor:
    """Return True for slots that crossed past the current terrain tile boundary."""
    half = tile_size_m / 2.0
    reached: torch.Tensor = torch.linalg.vector_norm(xy, dim=1) > half
    if edge_margin_m > 0.0:
        reached = reached | (xy.abs().amax(dim=1) >= half - edge_margin_m)
    return reached


class SignedFeetAirTime:
    """Isaac-Lab-exact signed feet air-time reward term.

    Rewards `(last_air_time - threshold_s)` on the first contact frame after
    swinging, gated by planar command speed. Unlike clamped variants, very
    short hops receive a negative term, matching Unitree Go2 locomotion recipes.
    """

    def __init__(
        self,
        *,
        foot_contact_fields: tuple[str, ...],
        batch_size: int,
        device: str | torch.device = "cpu",
        default_dt: float = 0.02,
    ) -> None:
        self._foot_contact_fields = foot_contact_fields
        self._batch_size = int(batch_size)
        self._device = torch.device(device)
        self._default_dt = float(default_dt)
        self._air_time = torch.zeros((self._batch_size, len(foot_contact_fields)), device=self._device)
        self._last_air_time = torch.zeros_like(self._air_time)
        self._contact_time = torch.zeros_like(self._air_time)

    @property
    def batch_size(self) -> int:
        return self._batch_size

    def resize(self, batch_size: int) -> None:
        if batch_size == self._batch_size:
            return
        self._batch_size = int(batch_size)
        self._air_time = torch.zeros((self._batch_size, len(self._foot_contact_fields)), device=self._device)
        self._last_air_time = torch.zeros_like(self._air_time)
        self._contact_time = torch.zeros_like(self._air_time)

    def reset(self, reset_mask: torch.Tensor) -> None:
        mask = reset_mask.to(device=self._device, dtype=torch.bool).reshape(-1)
        self._air_time[mask] = 0.0
        self._last_air_time[mask] = 0.0
        self._contact_time[mask] = 0.0

    def _slot_index(self, ctx: StepContext) -> torch.Tensor | None:
        if ctx.slot_ids is None or ctx._all_slots_contiguous:
            return None
        if int(ctx.slot_ids.numel()) == self._batch_size and bool(
            torch.equal(
                ctx.slot_ids,
                torch.arange(self._batch_size, device=ctx.slot_ids.device, dtype=ctx.slot_ids.dtype),
            )
        ):
            return None
        return ctx.slot_ids.to(device=self._device, dtype=torch.long)

    def _foot_forces(self, state: Mapping[str, torch.Tensor]) -> torch.Tensor:
        return torch.cat([state[name].reshape(-1, 1) for name in self._foot_contact_fields], dim=1)

    def __call__(
        self,
        ctx: StepContext,
        *,
        force_threshold: float,
        air_threshold: float,
        moving_threshold: float,
        command_channel: str = "velocity",
    ) -> torch.Tensor:
        if not math.isfinite(air_threshold) or air_threshold < 0.0:
            raise ConfigError(
                f"SignedFeetAirTime air_threshold must be finite and non-negative, got {air_threshold}",
                code="CONFIG_OUT_OF_RANGE",
                path="air_threshold",
            )
        if command_channel not in ctx.transition_state:
            raise ConfigError(
                f"missing published command channel {command_channel!r}",
                code="CONFIG_MISSING_FIELD",
                path=command_channel,
            )
        dt = float(ctx.transition_dt if ctx.transition_dt is not None else self._default_dt)
        forces = self._foot_forces(ctx.transition_state)
        in_contact = forces > force_threshold
        slots = self._slot_index(ctx)
        raw_air = self._air_time if slots is None else self._air_time[slots]
        raw_last = self._last_air_time if slots is None else self._last_air_time[slots]
        air_time = raw_air.to(device=forces.device, dtype=forces.dtype)
        first_contact = in_contact & (air_time > 0.0)
        last_air = torch.where(first_contact, air_time + dt, raw_last.to(device=forces.device, dtype=forces.dtype))
        reward = ((last_air - air_threshold) * first_contact.to(dtype=forces.dtype)).sum(dim=1)
        cmd = ctx.transition_state[command_channel].reshape(forces.shape[0], -1)
        moving = torch.linalg.vector_norm(cmd[:, :2], dim=1) > moving_threshold
        result: torch.Tensor = reward * moving.to(dtype=forces.dtype)
        return result

    def update(self, ctx: StepContext, *, force_threshold: float) -> None:
        dt = float(ctx.transition_dt if ctx.transition_dt is not None else self._default_dt)
        forces = self._foot_forces(ctx.transition_state)
        in_contact = forces > force_threshold
        slots = self._slot_index(ctx)
        raw_air = self._air_time if slots is None else self._air_time[slots]
        raw_last = self._last_air_time if slots is None else self._last_air_time[slots]
        raw_contact = self._contact_time if slots is None else self._contact_time[slots]
        air_time = raw_air.to(device=forces.device, dtype=forces.dtype)
        last_air = raw_last.to(device=forces.device, dtype=forces.dtype)
        contact_time = raw_contact.to(device=forces.device, dtype=forces.dtype)
        first_contact = in_contact & (air_time > 0.0)
        new_last = torch.where(first_contact, air_time + dt, last_air).to(device=self._device)
        new_air = torch.where(in_contact, torch.zeros_like(air_time), air_time + dt).to(device=self._device)
        new_contact = torch.where(in_contact, contact_time + dt, torch.zeros_like(contact_time)).to(device=self._device)
        if slots is None:
            self._last_air_time = new_last
            self._air_time = new_air
            self._contact_time = new_contact
        else:
            self._last_air_time[slots] = new_last
            self._air_time[slots] = new_air
            self._contact_time[slots] = new_contact


__all__ = [
    "SignedFeetAirTime",
    "tile_complete_mask",
]
