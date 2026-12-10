"""Common base contract shared by all MDP managers."""

from __future__ import annotations

from abc import ABC, abstractmethod

import torch


class ManagerBase(ABC):
    """Abstract base class unifying term introspection and reset lifecycle across MDP managers."""

    @property
    @abstractmethod
    def term_names(self) -> tuple[str, ...]:
        """Return the ordered names of active terms managed by this instance."""

    @abstractmethod
    def reset(self, mask: torch.Tensor | None = None) -> None:
        """Reset per-environment manager state for rows selected by ``mask`` (or all when None)."""

    def __repr__(self) -> str:
        return f"{type(self).__name__}(terms={list(self.term_names)})"


__all__ = ["ManagerBase"]
