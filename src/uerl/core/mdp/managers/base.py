"""Common base contracts shared by all MDP managers and stateful manager terms."""

from __future__ import annotations

import re
from abc import ABC, abstractmethod
from collections.abc import Sequence
from typing import Any

import torch


class ManagerTermBase(ABC):
    """Base class for stateful MDP manager terms.

    Matches Isaac Lab's ``ManagerTermBase`` contract: stateless terms remain
    plain callables, while stateful terms inherit from ``ManagerTermBase`` and
    implement ``__call__`` (and optionally ``reset``).
    """

    def reset(self, *args: Any, **kwargs: Any) -> None:
        """Reset per-environment term state."""

        del args, kwargs

    @abstractmethod
    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        """Evaluate or advance the term."""


class ManagerBase(ABC):
    """Abstract base class unifying term introspection, lookup, and reset across MDP managers."""

    @property
    @abstractmethod
    def active_terms(self) -> list[str] | dict[str, list[str]]:
        """Return active term names (flat list or grouped mapping)."""

    @abstractmethod
    def reset(self, mask: torch.Tensor | None = None) -> None:
        """Reset per-environment manager state for rows selected by ``mask`` (or all when None)."""

    def find_terms(self, name_keys: str | Sequence[str]) -> list[str]:
        """Find active terms whose names match one or more regular expressions."""

        terms = self.active_terms
        candidates = [name for names in terms.values() for name in names] if isinstance(terms, dict) else list(terms)
        patterns = [re.compile(name_keys)] if isinstance(name_keys, str) else [re.compile(key) for key in name_keys]
        matched: list[str] = []
        seen: set[str] = set()
        for candidate in candidates:
            if candidate in seen:
                continue
            if any(pattern.fullmatch(candidate) is not None for pattern in patterns):
                matched.append(candidate)
                seen.add(candidate)
        return matched

    def __repr__(self) -> str:
        return f"{type(self).__name__}(terms={self.active_terms})"


__all__ = ["ManagerBase", "ManagerTermBase"]
