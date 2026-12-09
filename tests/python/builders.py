"""Shared Test Data Builders for offline Python unit and integration tests."""

from __future__ import annotations

import math
from collections.abc import Sequence
from pathlib import Path

from uerl.core.config import RobotSpec, RobotTopology, merge_robot_spec
from uerl.tasks.phantomx.config import PHANTOMX_JOINTS, load_phantomx_training_config

_IDENTITY_FRAME: dict[str, list[float]] = {
    "position_metres": [0.0, 0.0, 0.0],
    "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
}


def build_revolute_joint_payload(
    name: str,
    parent_body_index: int,
    child_body_index: int,
    *,
    lower_limit: float = -1.0,
    upper_limit: float = 1.0,
    parent_x: float = 0.0,
) -> dict[str, object]:
    """Build a canonical 1-DOF revolute joint descriptor payload."""
    parent_frame = (
        _IDENTITY_FRAME
        if parent_x == 0.0
        else {
            "position_metres": [parent_x, 0.0, 0.0],
            "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
        }
    )
    return {
        "name": name,
        "parent_body_index": parent_body_index,
        "child_body_index": child_body_index,
        "degrees_of_freedom": 1,
        "coordinate": "twist",
        "coordinate_type": "revolute",
        "unit": "rad",
        "default_position": 0.0,
        "lower_limit": lower_limit,
        "upper_limit": upper_limit,
        "child_frame": _IDENTITY_FRAME,
        "parent_frame": parent_frame,
    }


def build_chain_topology(
    body_names: Sequence[str],
    joint_names: Sequence[str],
    *,
    asset_path: str = "/Game/Test/SK_Test",
    fixed_base: bool = False,
    lower_limit: float = -1.0,
    upper_limit: float = 1.0,
) -> RobotTopology:
    """Build a serial-chain RobotTopology connecting consecutive bodies."""
    if len(body_names) != len(joint_names) + 1:
        raise ValueError("body_names must contain exactly len(joint_names) + 1 entries")
    joints = [
        build_revolute_joint_payload(
            name,
            parent_body_index=index,
            child_body_index=index + 1,
            lower_limit=lower_limit,
            upper_limit=upper_limit,
        )
        for index, name in enumerate(joint_names)
    ]
    return RobotTopology.from_response(
        {
            "asset_path": asset_path,
            "body_names": list(body_names),
            "body_motion_types": ["simulated"] * len(body_names),
            "root_body_index": 0,
            "fixed_base": fixed_base,
            "joints": joints,
        }
    )


def build_phantomx_robot_spec(
    training_path: Path | None = None,
    *,
    joint_limit: float = math.pi,
    offset_legs: bool = True,
) -> RobotSpec:
    """Build a merged PhantomX RobotSpec using the canonical 6-leg topology."""
    training = (
        load_phantomx_training_config(training_path)
        if training_path is not None
        else load_phantomx_training_config()
    )
    body_names = ["base_link", *PHANTOMX_JOINTS]
    joints = [
        build_revolute_joint_payload(
            joint,
            parent_body_index=0 if index % 3 == 0 else index,
            child_body_index=index + 1,
            lower_limit=-joint_limit,
            upper_limit=joint_limit,
            parent_x=float(index - index % 3) if offset_legs else 0.0,
        )
        for index, joint in enumerate(PHANTOMX_JOINTS)
    ]
    topology = RobotTopology.from_response(
        {
            "asset_path": training.robot_asset_path,
            "body_names": body_names,
            "body_motion_types": ["simulated"] * len(body_names),
            "root_body_index": 0,
            "fixed_base": False,
            "joints": joints,
        }
    )
    return merge_robot_spec(training.robot_config, topology)
