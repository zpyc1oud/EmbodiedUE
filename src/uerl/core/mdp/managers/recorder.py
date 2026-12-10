"""Recorder manager and term base class aligned with Isaac Lab's RecorderManager."""

from __future__ import annotations

from collections.abc import Mapping
from types import MappingProxyType
from typing import Any, Generic, TypeVar

import torch

from uerl.errors import ConfigError

from .base import ManagerBase, ManagerTermBase

TPre = TypeVar("TPre")
TPost = TypeVar("TPost")
TEnd = TypeVar("TEnd")


class RecorderTerm(ManagerTermBase, Generic[TPre, TPost, TEnd]):
    """Base class for pluggable environment step/reset recorder terms."""

    def record_pre_step(self, data: TPre | None = None) -> None:
        """Hook invoked after action preprocessing and before physics stepping."""

        del data

    def record_post_step(self, data: TPost | None = None) -> None:
        """Hook invoked after transition scoring and before resets."""

        del data

    def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
        """Hook invoked before resetting slots selected by ``mask``."""

        del mask, data

    def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
        """Hook invoked after resetting slots selected by ``mask``."""

        del mask, data

    def record_step_end(self, data: TEnd | None = None) -> None:
        """Hook invoked at the end of ``step()`` once next observations are ready."""

        del data

    def reset(self, mask: torch.Tensor | None = None) -> None:
        """Reset per-environment recorder state for rows selected by ``mask``."""

        del mask

    def close(self) -> None:
        """Release any recorder-owned resources on environment close."""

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
        """Return registered recorder term names in execution order."""

        return list(self._terms.keys())

    @property
    def terms(self) -> Mapping[str, RecorderTerm[TPre, TPost, TEnd]]:
        """Return a read-only view of registered recorder terms."""

        return MappingProxyType(self._terms)

    @property
    def has_terms(self) -> bool:
        """Return whether at least one recorder term is active."""

        return bool(self._terms)

    def get_term(self, name: str) -> RecorderTerm[TPre, TPost, TEnd]:
        """Return the recorder term registered under ``name``."""

        term = self._terms.get(name)
        if term is None:
            raise ConfigError(
                f"unknown recorder term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"recorders.{name}",
            )
        return term

    def record_pre_step(self, data: TPre | None = None) -> None:
        """Notify all recorder terms before physics stepping."""

        for term in self._terms.values():
            term.record_pre_step(data)

    def record_post_step(self, data: TPost | None = None) -> None:
        """Notify all recorder terms after transition scoring."""

        for term in self._terms.values():
            term.record_post_step(data)

    def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
        """Notify all recorder terms before resetting selected slots."""

        for term in self._terms.values():
            term.record_pre_reset(mask, data)

    def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
        """Notify all recorder terms after resetting selected slots."""

        for term in self._terms.values():
            term.record_post_reset(mask, data)

    def record_step_end(self, data: TEnd | None = None) -> None:
        """Notify all recorder terms at the end of a completed control step."""

        for term in self._terms.values():
            term.record_step_end(data)

    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        """Reset all registered recorder terms."""

        for term in self._terms.values():
            term.reset(mask)
        return {}

    def close(self) -> None:
        """Close all registered recorder terms."""

        for term in self._terms.values():
            term.close()


__all__ = ["RecorderManager", "RecorderTerm"]
