from __future__ import annotations

from kinegen.core.config import ActuatorSpec, ConstraintFrame, JointTopology, RobotSpec, RobotTopology
from kinegen.core.direct import ROBOT_ACTUATOR_TARGET_FIELD, robot_actuator_action_schema

_FRAME = ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0))


def _robot_spec() -> RobotSpec:
    topology = RobotTopology(
        body_names=("base", "position", "effort"),
        body_motion_types=("simulated", "simulated", "simulated"),
        root_body_index=0,
        fixed_base=False,
        joints=(
            JointTopology("position_joint", 0, 1, 1, "twist", "revolute", "rad", -3.14, 3.14, _FRAME, _FRAME, 0.0),
            JointTopology("effort_joint", 0, 2, 1, "linear_x", "prismatic", "m", None, None, _FRAME, _FRAME, 0.0),
        ),
    )
    return RobotSpec(
        actuators=(
            ActuatorSpec("position_joint", 0, 1, "revolute", "twist", "position", "rad", 10.0, 1.0, 20.0, 0.2, 0.5, 0),
            ActuatorSpec("effort_joint", 1, 2, "prismatic", "linear_x", "effort", "N", 0.0, 1.0, 5.0, 0.0, 3.0, 1),
        ),
        observations=(),
        reset=(),
        body_names=("base", "position", "effort"),
        topology=topology,
    )


def test_action_schema_is_one_target_vector_with_column_metadata() -> None:
    descriptor = robot_actuator_action_schema(_robot_spec())[0]

    assert descriptor["name"] == ROBOT_ACTUATOR_TARGET_FIELD
    assert descriptor["shape"] == (2,)
    assert descriptor["unit"] == "mixed"
    assert descriptor["extensions"]["columns"] == (
        {
            "index": 0,
            "joint": "position_joint",
            "joint_index": 0,
            "coordinate_type": "revolute",
            "unit": "rad",
            "target_mode": "position",
        },
        {
            "index": 1,
            "joint": "effort_joint",
            "joint_index": 1,
            "coordinate_type": "prismatic",
            "unit": "N",
            "target_mode": "effort",
        },
    )
