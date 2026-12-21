from __future__ import annotations

from collections.abc import Mapping
from types import MappingProxyType
from typing import Any

from ..config.robot import RobotSpec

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


__all__ = ["ROBOT_ACTUATOR_TARGET_FIELD", "robot_actuator_action_schema"]
