"""Common base contracts shared by all MDP managers and stateful manager terms."""

from __future__ import annotations

import re
from abc import ABC, abstractmethod
from collections.abc import Sequence
from dataclasses import asdict, is_dataclass
from typing import Any, Protocol, runtime_checkable

import torch


@runtime_checkable
class _HasTermCfg(Protocol):
    cfg: Any


@runtime_checkable
class ResettableTerm(Protocol):
    """Protocol for stateful manager terms that expose a ``reset`` method."""

    def reset(self, *args: Any, **kwargs: Any) -> Any: ...


class ManagerTermBase(ABC):
    """Base class for stateful MDP manager terms.

    Matches Isaac Lab's ``ManagerTermBase`` contract: stateless terms remain
    plain callables, while stateful terms inherit from ``ManagerTermBase`` and
    implement ``__call__`` (and optionally ``reset`` / ``serialize``).
    """

    def reset(self, *args: Any, **kwargs: Any) -> dict[str, Any] | None:
        del args, kwargs
        return None

    def serialize(self) -> dict[str, Any]:
        term_cfg = self.cfg if isinstance(self, _HasTermCfg) else None
        if term_cfg is not None and is_dataclass(term_cfg) and not isinstance(term_cfg, type):
            return {"cfg": asdict(term_cfg)}
        return {"cfg": term_cfg}

    @abstractmethod
    def __call__(self, *args: Any, **kwargs: Any) -> Any:
        pass


class ManagerBase(ABC):
    """Abstract base class unifying term introspection, lookup, and reset across MDP managers."""

    @property
    @abstractmethod
    def active_terms(self) -> list[str] | dict[str, list[str]]:
        pass

    @abstractmethod
    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        pass

    def find_terms(self, name_keys: str | Sequence[str]) -> list[str]:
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


__all__ = ["ManagerBase", "ManagerTermBase", "ResettableTerm"]
