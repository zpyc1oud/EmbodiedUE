"""Common base contract shared by all MDP managers."""

from __future__ import annotations

from abc import ABC, abstractmethod


class ManagerBase(ABC):
    """Abstract base class unifying term introspection across MDP managers."""

    @property
    @abstractmethod
    def term_names(self) -> tuple[str, ...]:
        """Return the ordered names of active terms managed by this instance."""

    def __repr__(self) -> str:
        return f"{type(self).__name__}(terms={list(self.term_names)})"


__all__ = ["ManagerBase"]
