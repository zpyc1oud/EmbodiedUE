"""Command manager, CommandTerm base class, and command-source protocols for MDP tasks."""

from __future__ import annotations

from abc import abstractmethod
from collections.abc import Mapping
from dataclasses import dataclass
from types import MappingProxyType
from typing import Any, Protocol, runtime_checkable

import torch

from uerl.errors import ConfigError

from .base import ManagerBase, ManagerTermBase


class CommandTerm(ManagerTermBase):
    """Abstract base class for stateful command generator terms (aligned with Isaac Lab)."""

    @property
    @abstractmethod
    def command(self) -> torch.Tensor:
        """Return the current command tensor."""

    @abstractmethod
    def compute(self, dt: float) -> None:
        """Advance command timers and update commands for step duration ``dt``."""

    def reset(
        self,
        mask: torch.Tensor | None = None,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> None:
        """Reset per-environment command state for rows selected by ``mask``."""

        del mask, post_reset_state

    def __call__(self, dt: float) -> torch.Tensor:
        self.compute(dt)
        return self.command


class CommandSource(Protocol):
    """Supplies named command channels for observation ``command`` ops."""

    def current(self) -> Mapping[str, torch.Tensor]:
        """Return the latest command tensors keyed by channel name."""

    def channels(self) -> Mapping[str, int]:
        """Return declared channel name → width (assemble-time contract)."""


@runtime_checkable
class CurriculumBindableCommandSource(Protocol):
    """CommandSource that consumes curriculum latch channels."""

    def bind_curriculum(self, source: CommandSource) -> None:
        """Attach the curriculum manager's latch ``CommandSource``."""


@runtime_checkable
class CurriculumManagerBindable(Protocol):
    """CommandSource that accepts a CurriculumManager reference."""

    def bind_curriculum_manager(self, manager: object) -> None:
        """Attach the task's curriculum manager."""


@runtime_checkable
class ControlDtAwareCommandSource(Protocol):
    """CommandSource that records control interval duration before updating."""

    def note_control_dt(self, dt: float) -> None:
        """Record the control interval duration ``dt``."""


@runtime_checkable
class StatefulCommandSource(Protocol):
    """CommandSource that refreshes its output from current environment state."""

    def update(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        """Refresh command values from ``raw_state``."""


@runtime_checkable
class ResettableCommandSource(Protocol):
    """Legacy CommandSource implementing a two-argument reset hook."""

    def reset(self, mask: torch.Tensor, post_reset_state: Mapping[str, torch.Tensor]) -> None:
        """Reset command state for rows selected by ``mask``."""


def normalize_command_reset_mask(
    mask: torch.Tensor | None,
    batch_size: int,
    device: str | torch.device,
) -> torch.Tensor:
    """Normalize and validate a command reset mask to shape ``(batch_size,)`` bool."""

    reset_mask = (
        torch.ones(batch_size, dtype=torch.bool, device=device)
        if mask is None
        else mask.to(device=device, dtype=torch.bool).reshape(-1)
    )
    if int(reset_mask.shape[0]) != batch_size:
        raise ConfigError(
            f"reset_mask length {reset_mask.shape[0]} != batch_size {batch_size}",
            code="CONFIG_OUT_OF_RANGE",
            path="reset_mask",
        )
    return reset_mask


@dataclass(frozen=True, slots=True)
class EmptyCommandSource:
    """CartPole-style empty command source — no channels."""

    def current(self) -> Mapping[str, torch.Tensor]:
        return {}

    def channels(self) -> Mapping[str, int]:
        return {}


class CommandManager(ManagerBase):
    """Manage one or more named command sources under the shared ``ManagerBase`` contract."""

    def __init__(self, terms: Mapping[str, CommandSource] | CommandSource | None = None) -> None:
        if terms is None:
            normalized: dict[str, CommandSource] = {}
        elif isinstance(terms, Mapping):
            normalized = {}
            seen_channels: set[str] = set()
            for name, source in terms.items():
                if not name:
                    raise ConfigError(
                        "command term name must be non-empty",
                        code="CONFIG_OUT_OF_RANGE",
                        path="commands",
                    )
                for channel in source.channels():
                    if channel in seen_channels:
                        raise ConfigError(
                            f"duplicate command channel {channel!r} across command terms",
                            code="CONFIG_OUT_OF_RANGE",
                            path=f"commands.{name}",
                        )
                    seen_channels.add(channel)
                normalized[name] = source
        else:
            normalized = {"command": terms}
        self._terms = normalized

    @property
    def terms(self) -> Mapping[str, CommandSource]:
        """Return registered command sources keyed by term name."""

        return MappingProxyType(self._terms)

    @property
    def source(self) -> CommandSource:
        """Return the single wrapped command source (or ``EmptyCommandSource`` when empty)."""

        if not self._terms:
            return EmptyCommandSource()
        if len(self._terms) > 1:
            raise ConfigError(
                "CommandManager has multiple terms; access `.terms[name]` instead of `.source`",
                code="CONFIG_OUT_OF_RANGE",
                path="commands",
            )
        return next(iter(self._terms.values()))

    @property
    def active_terms(self) -> list[str]:
        """Return registered command term names in registration order."""

        return list(self._terms.keys())

    def get_term(self, name: str) -> CommandSource:
        """Return the command term registered under ``name``."""

        term = self._terms.get(name)
        if term is None:
            raise ConfigError(
                f"unknown command term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"commands.{name}",
            )
        return term

    def channels(self) -> Mapping[str, int]:
        """Return aggregated channel name → width mapping across all terms."""

        merged: dict[str, int] = {}
        for source in self._terms.values():
            merged.update(source.channels())
        return merged

    def current(self) -> Mapping[str, torch.Tensor]:
        """Return aggregated command tensors keyed by channel name across all terms."""

        merged: dict[str, torch.Tensor] = {}
        for source in self._terms.values():
            merged.update(source.current())
        return merged

    def get_command(self, channel: str) -> torch.Tensor:
        """Return the latest command tensor for ``channel``."""

        return self.current()[channel]

    def bind_curriculum(self, source: CommandSource) -> bool:
        """Attach a curriculum latch source to every bindable command term."""

        bound = False
        for term in self._terms.values():
            if isinstance(term, CurriculumBindableCommandSource):
                term.bind_curriculum(source)
                bound = True
        return bound

    def bind_curriculum_manager(self, manager: object) -> None:
        """Attach a CurriculumManager to any command term that accepts one."""

        for term in self._terms.values():
            if isinstance(term, CurriculumManagerBindable):
                term.bind_curriculum_manager(manager)

    def refresh(
        self,
        raw_state: Mapping[str, torch.Tensor],
        *,
        dt: float | None = None,
    ) -> None:
        """Advance and refresh all stateful command terms for the current state."""

        for term in self._terms.values():
            if dt is not None:
                if isinstance(term, CommandTerm):
                    term.compute(dt)
                elif isinstance(term, ControlDtAwareCommandSource):
                    term.note_control_dt(dt)
            if isinstance(term, StatefulCommandSource):
                term.update(raw_state)

    def reset(
        self,
        mask: torch.Tensor | None = None,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> dict[str, Any]:
        """Reset any stateful command terms when ``mask`` is provided."""

        if mask is None:
            return {}
        for term in self._terms.values():
            if isinstance(term, CommandTerm):
                term.reset(mask, post_reset_state)
                continue
            if post_reset_state is not None and isinstance(term, ResettableCommandSource):
                term.reset(mask, post_reset_state)
        return {}


__all__ = [
    "CommandManager",
    "CommandSource",
    "CommandTerm",
    "ControlDtAwareCommandSource",
    "CurriculumBindableCommandSource",
    "CurriculumManagerBindable",
    "EmptyCommandSource",
    "ResettableCommandSource",
    "StatefulCommandSource",
    "normalize_command_reset_mask",
]
