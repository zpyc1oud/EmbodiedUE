"""Command manager and command-source protocols for MDP tasks."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from typing import Protocol, runtime_checkable

import torch

from .base import ManagerBase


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


@dataclass(frozen=True, slots=True)
class EmptyCommandSource:
    """CartPole-style empty command source — no channels."""

    def current(self) -> Mapping[str, torch.Tensor]:
        return {}

    def channels(self) -> Mapping[str, int]:
        return {}


class CommandManager(ManagerBase):
    """Manage a task's command source under the shared ``ManagerBase`` contract."""

    def __init__(self, source: CommandSource | None = None) -> None:
        self._source: CommandSource = EmptyCommandSource() if source is None else source

    @property
    def source(self) -> CommandSource:
        """Return the underlying command source."""

        return self._source

    @property
    def term_names(self) -> tuple[str, ...]:
        """Return declared command channel names in registration order."""

        return tuple(self._source.channels().keys())

    def channels(self) -> Mapping[str, int]:
        """Return declared channel name → width mapping."""

        return self._source.channels()

    def current(self) -> Mapping[str, torch.Tensor]:
        """Return the latest command tensors keyed by channel name."""

        return self._source.current()

    def bind_curriculum(self, source: CommandSource) -> bool:
        """Attach a curriculum latch source if the wrapped source supports it."""

        if isinstance(self._source, CurriculumBindableCommandSource):
            self._source.bind_curriculum(source)
            return True
        return False


__all__ = [
    "CommandManager",
    "CommandSource",
    "CurriculumBindableCommandSource",
    "EmptyCommandSource",
]
