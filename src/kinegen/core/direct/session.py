"""Define the typed Session seam consumed by the framework-independent Direct environment."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from typing import Any, Protocol

import torch

from ..config.robot import RobotSpec
from ..mdp.lib.events import EventEffect
from .robot_observation import ObservationShapeTable
from .types import InitialState, PhysicalCommandBatch, PostResetState, SessionSchema, TransitionState


class DirectSession(Protocol):
    """Define the typed Worker operations required by ``KineGenDirectEnv``.

    Implementations expose one stable batch with ``num_slots`` rows. Lifecycle
    calls follow Initialize, Ready, initial Reset, Step/Reset, and Close order;
    the environment owns the decision of which rows to reset.
    """

    num_slots: int

    @property
    def descriptor(self) -> Mapping[str, Any]: ...

    @property
    def last_step_timing(self) -> Mapping[str, float]: ...

    @property
    def last_reset_timing(self) -> Mapping[str, float]: ...

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState: ...

    def acknowledge_ready(self) -> None: ...

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState: ...

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]: ...

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState: ...

    def close(self, reason: str = "session_close") -> None: ...


__all__ = ["DirectSession"]
