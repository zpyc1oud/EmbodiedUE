"""Shared assemble helpers for MDP managers."""

from __future__ import annotations

from typing import Any

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import RobotSpec
from uerl.errors import ConfigError


def prepare_term_params(params: dict[str, Any], spec: RobotSpec) -> dict[str, Any]:
    """Resolve ``RobotEntityCfg`` values inside term params against ``spec``."""

    prepared: dict[str, Any] = {}
    for key, value in params.items():
        if isinstance(value, RobotEntityCfg):
            if not value.resolved:
                value.resolve(spec)
            prepared[key] = value
        else:
            prepared[key] = value
    return prepared


def validate_scale_param(
    scale: float | tuple[float, ...],
    width: int,
    *,
    path: str,
    width_label: str = "term width",
) -> float | tuple[float, ...]:
    """Validate a scalar or per-column scale parameter against expected width."""

    if isinstance(scale, tuple):
        if len(scale) != width:
            raise ConfigError(
                f"scale length {len(scale)} != {width_label} {width}",
                code="CONFIG_OUT_OF_RANGE",
                path=path,
            )
        return scale
    return float(scale)


__all__ = ["prepare_term_params", "validate_scale_param"]
