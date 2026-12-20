"""Resolve policy actions into one indexed generic-robot target field."""

from __future__ import annotations

from collections.abc import Mapping
from functools import lru_cache
from types import MappingProxyType
from typing import Any

import torch

from ..config.robot import ActuatorSpec, RobotSpec
from .types import PhysicalCommandBatch

ROBOT_ACTUATOR_TARGET_FIELD = "robot.actuator.target"


def robot_actuator_action_schema(spec: RobotSpec) -> tuple[Mapping[str, Any], ...]:
    units = {actuator.target_unit for actuator in spec.actuators}
    unit = next(iter(units)) if len(units) == 1 else "mixed"
    columns = tuple(
        MappingProxyType(
            {
                "index": actuator.index,
                "joint": actuator.joint,
                "joint_index": actuator.joint_index,
                "coordinate_type": actuator.coordinate_type,
                "unit": actuator.target_unit,
                "target_mode": actuator.target_mode,
            }
        )
        for actuator in spec.actuators
    )
    return (
        MappingProxyType(
            {
                "name": ROBOT_ACTUATOR_TARGET_FIELD,
                "dtype": "float32",
                "shape": (len(spec.actuators),),
                "unit": unit,
                "frame": "slot/robot",
                "semantic": "actuator_target",
                "source": "uerl.robot",
                "extensions": MappingProxyType({"columns": columns}),
            }
        ),
    )


@lru_cache(maxsize=32)
@torch.inference_mode(False)
def _action_rows(actuators: tuple[ActuatorSpec, ...], device: torch.device) -> tuple[torch.Tensor, torch.Tensor]:
    offsets = [a.default_pos if a.target_mode == "position" else 0.0 for a in actuators]
    return (
        torch.tensor(offsets, dtype=torch.float32, device=device),
        torch.tensor([a.action_scale for a in actuators], dtype=torch.float32, device=device),
    )


def resolve_robot_actions(spec: RobotSpec, policy_actions: torch.Tensor) -> PhysicalCommandBatch:
    actuator_count = len(spec.actuators)
    if policy_actions.ndim != 2 or policy_actions.shape[1] != actuator_count:
        raise ValueError(f"Robot policy actions must have shape (num_rows, {actuator_count})")

    actions = policy_actions.to(dtype=torch.float32)
    defaults, scales = _action_rows(spec.actuators, actions.device)
    targets = defaults + actions * scales
    return PhysicalCommandBatch({ROBOT_ACTUATOR_TARGET_FIELD: targets})


__all__ = ["ROBOT_ACTUATOR_TARGET_FIELD", "resolve_robot_actions", "robot_actuator_action_schema"]
