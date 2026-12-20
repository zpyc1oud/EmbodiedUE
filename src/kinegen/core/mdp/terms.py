from __future__ import annotations

import math
from dataclasses import field
from typing import Any, Literal

from kinegen.core.config.configspec import MISSING, configspec
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.errors import ConfigError


@configspec
class UniformNoiseCfg:
    n_min: float = -1.0
    n_max: float = 1.0
    operation: Literal["add", "scale", "abs"] = "add"

    def __post_init__(self) -> None:
        if not math.isfinite(self.n_min) or not math.isfinite(self.n_max) or self.n_min > self.n_max:
            raise ConfigError(
                f"UniformNoiseCfg requires finite n_min <= n_max, got ({self.n_min}, {self.n_max})",
                code="CONFIG_OUT_OF_RANGE",
                path="noise",
            )
        if self.operation not in ("add", "scale", "abs"):
            raise ConfigError(
                f"unsupported noise operation {self.operation!r}",
                code="CONFIG_OUT_OF_RANGE",
                path="noise.operation",
            )


@configspec
class GaussianNoiseCfg:
    mean: float = 0.0
    std: float = 1.0
    operation: Literal["add", "scale", "abs"] = "add"

    def __post_init__(self) -> None:
        if not math.isfinite(self.mean) or not math.isfinite(self.std) or self.std < 0.0:
            raise ConfigError(
                f"GaussianNoiseCfg requires finite mean and std >= 0, got mean={self.mean}, std={self.std}",
                code="CONFIG_OUT_OF_RANGE",
                path="noise",
            )
        if self.operation not in ("add", "scale", "abs"):
            raise ConfigError(
                f"unsupported noise operation {self.operation!r}",
                code="CONFIG_OUT_OF_RANGE",
                path="noise.operation",
            )


ObsNoiseCfg = UniformNoiseCfg | GaussianNoiseCfg


@configspec
class DoneTermCfg:
    func: Any = MISSING
    time_out: bool = False
    params: dict[str, Any] = field(default_factory=dict)


@configspec
class TerminationCfg:
    terms: dict[str, DoneTermCfg] = MISSING


@configspec
class RewTermCfg:
    func: Any = MISSING
    weight: float = MISSING
    params: dict[str, Any] = field(default_factory=dict)
    consumes_terminations: bool = False
    time_mode: Literal["transition", "rate"] = "transition"


@configspec
class RewardCfg:
    terms: dict[str, RewTermCfg] = MISSING
    reference_dt_s: float | None = None


@configspec
class ActionTermCfg:
    entity: RobotEntityCfg = MISSING
    target_mode: Literal["position", "effort"] = "position"
    clip: tuple[float, float] | None = (-1.0, 1.0)
    scale: float | tuple[float, ...] = 1.0
    use_default_offset: bool = True


@configspec
class ActionCfg:
    terms: dict[str, ActionTermCfg] = MISSING


@configspec
class ObsTermCfg:
    op: str = MISSING
    params: dict[str, Any] = field(default_factory=dict)
    inputs: tuple[str, ...] = ()
    scale: float | tuple[float, ...] = 1.0
    clip: tuple[float, float] | None = None
    noise: ObsNoiseCfg | None = None


@configspec
class ObsGroupCfg:
    terms: dict[str, ObsTermCfg] = field(default_factory=dict)
    concatenate: bool = True
    members: tuple[str, ...] | None = None
    enable_corruption: bool = False


@configspec
class ObservationCfg:
    groups: dict[str, ObsGroupCfg] = MISSING


@configspec
class CurrTermCfg:
    term_class: Any = MISSING
    params: dict[str, Any] = field(default_factory=dict)


@configspec
class CurriculumCfg:
    terms: dict[str, CurrTermCfg] = MISSING


@configspec
class EventTermCfg:
    func: Any = MISSING
    mode: Literal["startup", "reset", "interval"] = MISSING
    interval_range_s: tuple[float, float] | None = None
    params: dict[str, Any] = field(default_factory=dict)


@configspec
class EventCfg:
    terms: dict[str, EventTermCfg] = MISSING


__all__ = [
    "ActionCfg",
    "ActionTermCfg",
    "CurrTermCfg",
    "CurriculumCfg",
    "DoneTermCfg",
    "EventCfg",
    "EventTermCfg",
    "GaussianNoiseCfg",
    "ObsGroupCfg",
    "ObsNoiseCfg",
    "ObsTermCfg",
    "ObservationCfg",
    "RewTermCfg",
    "RewardCfg",
    "TerminationCfg",
    "UniformNoiseCfg",
]
