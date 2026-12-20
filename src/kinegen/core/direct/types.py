from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, field
from types import MappingProxyType
from typing import Any, Protocol, cast

import torch


def _readonly_mapping(values: Mapping[str, torch.Tensor]) -> Mapping[str, torch.Tensor]:
    if isinstance(values, MappingProxyType):
        return values
    return MappingProxyType(dict(values))


def _freeze_schema_value(value: Any) -> Any:
    if isinstance(value, Mapping):
        return MappingProxyType({str(key): _freeze_schema_value(item) for key, item in value.items()})
    if isinstance(value, (list, tuple)):
        return tuple(_freeze_schema_value(item) for item in value)
    return value


def _thaw_schema_value(value: Any) -> Any:
    if isinstance(value, Mapping):
        return {str(key): _thaw_schema_value(item) for key, item in value.items()}
    if isinstance(value, tuple):
        return [_thaw_schema_value(item) for item in value]
    return value


@dataclass(frozen=True, slots=True)
class PhysicalCommandBatch:
    values: Mapping[str, torch.Tensor]

    def __post_init__(self) -> None:
        object.__setattr__(self, "values", _readonly_mapping(self.values))

    def __getitem__(self, name: str) -> torch.Tensor:
        return self.values[name]


@dataclass(frozen=True, slots=True)
class StateBatch:
    values: Mapping[str, torch.Tensor]
    state_valid: torch.Tensor
    slot_fault_code: torch.Tensor
    episode_index: torch.Tensor

    def __post_init__(self) -> None:
        object.__setattr__(self, "values", _readonly_mapping(self.values))

    def __getitem__(self, name: str) -> torch.Tensor:
        return self.values[name]


@dataclass(frozen=True, slots=True)
class InitialState(StateBatch):
    pass


@dataclass(frozen=True, slots=True)
class TransitionState(StateBatch):
    pass


@dataclass(frozen=True, slots=True)
class PostResetState(StateBatch):
    pass


@dataclass(frozen=True, slots=True)
class TerminationResult:
    terminated: torch.Tensor
    truncated: torch.Tensor
    reason: Mapping[str, Any] = field(default_factory=lambda: MappingProxyType({}))

    def __post_init__(self) -> None:
        object.__setattr__(self, "reason", MappingProxyType(dict(self.reason)))


@dataclass(frozen=True, slots=True)
class StepContext:
    raw_state: Mapping[str, torch.Tensor]
    previous_policy_actions: torch.Tensor
    policy_actions: torch.Tensor
    physical_command: PhysicalCommandBatch
    transition_state: Mapping[str, torch.Tensor]
    state_valid: torch.Tensor
    slot_fault_code: torch.Tensor
    episode_steps: torch.Tensor
    transition_dt: float | None = None
    slot_ids: torch.Tensor | None = None
    episode_elapsed_s: torch.Tensor | None = None
    _all_slots_contiguous: bool = field(default=False, repr=False, compare=False)
    _cache: dict[Any, Any] = field(default_factory=dict, init=False, repr=False, compare=False)

    def __post_init__(self) -> None:
        object.__setattr__(self, "raw_state", _readonly_mapping(self.raw_state))
        object.__setattr__(self, "transition_state", _readonly_mapping(self.transition_state))


@dataclass(frozen=True, slots=True)
class SessionSchema:
    state_requirements: tuple[Mapping[str, Any], ...]
    action_schema: tuple[Mapping[str, Any], ...]

    def __post_init__(self) -> None:
        object.__setattr__(
            self,
            "state_requirements",
            tuple(_freeze_schema_value(item) for item in self.state_requirements),
        )
        object.__setattr__(self, "action_schema", tuple(_freeze_schema_value(item) for item in self.action_schema))

    def as_request(self) -> dict[str, list[dict[str, Any]]]:
        state_requirements = [_thaw_schema_value(item) for item in self.state_requirements]
        action_schema = [_thaw_schema_value(item) for item in self.action_schema]
        return {
            "state_requirements": cast(list[dict[str, Any]], state_requirements),
            "action_schema": cast(list[dict[str, Any]], action_schema),
        }


class TrainingDebugSink(Protocol):
    def captures(self, step: int) -> bool: ...

    def record(self, stage: str, step: int, values: Mapping[str, object]) -> None: ...


__all__ = [
    "InitialState",
    "PhysicalCommandBatch",
    "PostResetState",
    "SessionSchema",
    "StateBatch",
    "StepContext",
    "TerminationResult",
    "TrainingDebugSink",
    "TransitionState",
]
