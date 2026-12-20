"""Recorder manager and term base class aligned with Isaac Lab's RecorderManager."""

from __future__ import annotations

from collections.abc import Mapping
from types import MappingProxyType
from typing import Any, Generic, TypeVar

import torch

from kinegen.errors import ConfigError

from .base import ManagerBase, ManagerTermBase

TPre = TypeVar("TPre")
TPost = TypeVar("TPost")
TEnd = TypeVar("TEnd")


class RecorderTerm(ManagerTermBase, Generic[TPre, TPost, TEnd]):
    """Base class for pluggable environment step/reset recorder terms."""

    def record_pre_step(self, data: TPre | None = None) -> None:
        del data

    def record_post_step(self, data: TPost | None = None) -> None:
        del data

    def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
        del mask, data

    def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
        del mask, data

    def record_step_end(self, data: TEnd | None = None) -> None:
        del data

    def reset(self, mask: torch.Tensor | None = None) -> None:
        del mask

    def close(self) -> None:
        pass

    def __call__(self, *args: Any, **kwargs: Any) -> None:
        del args, kwargs


class RecorderManager(ManagerBase, Generic[TPre, TPost, TEnd]):
    """Coordinate named :class:`RecorderTerm` hooks across environment step/reset lifecycles."""

    def __init__(self, terms: Mapping[str, RecorderTerm[TPre, TPost, TEnd]] | None = None) -> None:
        normalized: dict[str, RecorderTerm[TPre, TPost, TEnd]] = {}
        if terms is not None:
            for name, term in terms.items():
                if not name:
                    raise ConfigError(
                        "recorder term names must be non-empty",
                        code="CONFIG_OUT_OF_RANGE",
                        path="recorders",
                    )
                if not isinstance(term, RecorderTerm):
                    raise TypeError(f"recorder term {name!r} must be a RecorderTerm")
                normalized[name] = term
        self._terms = normalized

    @property
    def active_terms(self) -> list[str]:
        return list(self._terms.keys())

    @property
    def terms(self) -> Mapping[str, RecorderTerm[TPre, TPost, TEnd]]:
        return MappingProxyType(self._terms)

    @property
    def has_terms(self) -> bool:
        return bool(self._terms)

    def get_term(self, name: str) -> RecorderTerm[TPre, TPost, TEnd]:
        term = self._terms.get(name)
        if term is None:
            raise ConfigError(
                f"unknown recorder term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"recorders.{name}",
            )
        return term

    def record_pre_step(self, data: TPre | None = None) -> None:
        for term in self._terms.values():
            term.record_pre_step(data)

    def record_post_step(self, data: TPost | None = None) -> None:
        for term in self._terms.values():
            term.record_post_step(data)

    def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
        for term in self._terms.values():
            term.record_pre_reset(mask, data)

    def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
        for term in self._terms.values():
            term.record_post_reset(mask, data)

    def record_step_end(self, data: TEnd | None = None) -> None:
        for term in self._terms.values():
            term.record_step_end(data)

    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        for term in self._terms.values():
            term.reset(mask)
        return {}

    def close(self) -> None:
        for term in self._terms.values():
            term.close()


__all__ = ["RecorderManager", "RecorderTerm"]
