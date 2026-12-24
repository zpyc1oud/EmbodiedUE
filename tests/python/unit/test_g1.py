from __future__ import annotations

import pytest

from kinegen.assets.robots import get_robot_asset
from kinegen.assets.robots.g1 import (
    _G1_JOINT_HALF_RANGES_RAD,
    G1_BODIES,
    G1_CFG,
    G1_FEET,
    G1_JOINTS,
    G1_RESET_HEIGHT_M,
    G1_UE_DEFAULT_JOINT_POS,
)
from kinegen.core.config.robot import (
    ConstraintFrame,
    JointTopology,
    ObsType,
    RobotSpec,
    RobotTopology,
    merge_robot_spec,
)
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.tasks.g1 import G1_FLAT_TASK_ID, G1_ROUGH_TASK_ID, G1Task, G1TaskConfig
from kinegen.tasks.registry import create_default_registry


def _mock_g1_spec() -> RobotSpec:
    topology = RobotTopology(
        body_names=G1_BODIES,
        body_motion_types=tuple("simulated" for _ in G1_BODIES),
        root_body_index=0,
        fixed_base=False,
        joints=tuple(
            JointTopology(
                name=name,
                parent_body_index=0,
                child_body_index=1 + (i % (len(G1_BODIES) - 1)),
                degrees_of_freedom=1,
                coordinate="twist",
                coordinate_type="revolute",
                unit="rad",
                lower_limit=-_G1_JOINT_HALF_RANGES_RAD[name],
                upper_limit=_G1_JOINT_HALF_RANGES_RAD[name],
                child_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                parent_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                default_position=0.0,
            )
            for i, name in enumerate(G1_JOINTS)
        ),
    )
    return merge_robot_spec(G1_CFG.to_robot_config(), topology)


def _mock_shapes() -> ObservationShapeTable:
    return ObservationShapeTable(
        {
            ObsType.BODY_POSE: (7,),
            ObsType.BODY_LINEAR_VELOCITY: (3,),
            ObsType.BODY_ANGULAR_VELOCITY: (3,),
            ObsType.JOINT_POSITION: (1,),
            ObsType.JOINT_VELOCITY: (1,),
            ObsType.CONTACT_FORCE: (1,),
            ObsType.CONTACT: (1,),
            ObsType.GROUND_CLEARANCE: (1,),
        }
    )


def test_g1_asset_cfg_and_default_positions_within_limits() -> None:
    assert get_robot_asset("g1") is G1_CFG
    assert len(G1_BODIES) == 38
    assert len(G1_JOINTS) == 37
    assert G1_FEET == ("left_ankle_roll_link", "right_ankle_roll_link")
    assert G1_RESET_HEIGHT_M == pytest.approx(0.74)

    robot_cfg = G1_CFG.to_robot_config()
    assert len(robot_cfg.actuators) == 37
    assert {act.joint for act in robot_cfg.actuators} == set(G1_JOINTS)

    for joint, q_ue in G1_UE_DEFAULT_JOINT_POS.items():
        half = _G1_JOINT_HALF_RANGES_RAD[joint]
        assert -half <= q_ue <= half, f"{joint} default {q_ue} outside [-{half}, {half}]"


@pytest.mark.parametrize(("task_id", "expected_obs_dim"), [(G1_FLAT_TASK_ID, 123), (G1_ROUGH_TASK_ID, 310)])
def test_g1_task_creation_and_observation_widths(task_id: str, expected_obs_dim: int) -> None:
    registry = create_default_registry()
    cfg = registry.create_task_config(task_id)
    assert isinstance(cfg, G1TaskConfig)
    task = G1Task(cfg, robot_spec=_mock_g1_spec(), observation_shapes=_mock_shapes())
    assert task._require_observations().group_widths["policy"] == expected_obs_dim
    assert task.num_actions == 37
    if task_id == G1_ROUGH_TASK_ID:
        assert registry.create_curriculum(task_id, cfg, num_envs=4, device="cpu", run_seed=42) is not None
    else:
        assert registry.create_curriculum(task_id, cfg, num_envs=4, device="cpu", run_seed=42) is None
