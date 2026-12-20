"""Built-in Unitree Go2 Robot asset declaration."""

from __future__ import annotations

import math

from ...core.config.robot import ObsType, ResetTargetType
from .base import ActuatorGroupCfg, ObsSelectorCfg, ResetTargetCfg, RobotAssetCfg, RobotInitStateCfg

GO2_ASSET_REF = "go2"
GO2_ASSET_PATH = "/Game/Robots/Go2/SK_Go2.SK_Go2"
GO2_NOMINAL_BASE_MASS_KG = 6.923
GO2_RESET_HEIGHT_M = 0.40

# Exact Isaac Lab Unitree Go2 revolute joint order.
GO2_JOINTS = (
    "FL_hip_joint",
    "FR_hip_joint",
    "RL_hip_joint",
    "RR_hip_joint",
    "FL_thigh_joint",
    "FR_thigh_joint",
    "RL_thigh_joint",
    "RR_thigh_joint",
    "FL_calf_joint",
    "FR_calf_joint",
    "RL_calf_joint",
    "RR_calf_joint",
)

# Consolidated 13-body PhysicsAsset (6 internal fixed joints merged at import time).
GO2_BODIES = (
    "base",
    "FL_hip",
    "FR_hip",
    "RL_hip",
    "RR_hip",
    "FL_thigh",
    "FR_thigh",
    "RL_thigh",
    "RR_thigh",
    "FL_calf",
    "FR_calf",
    "RL_calf",
    "RR_calf",
)

GO2_FEET_GROUPS = ("fl_foot", "fr_foot", "rl_foot", "rr_foot")

# Isaac Lab nominal standing angles converted into UE's midpoint-centered
# angular constraint frame (q_ue = q_usd - 0.5 * (lower_usd + upper_usd)).
# Midpoints from the verified Go2 USD manifest:
#   *_hip_joint:    [-60,  60] deg ->  0.0 deg
#   F*_thigh_joint: [-90, 200] deg -> +55.0 deg
#   R*_thigh_joint: [-30, 260] deg -> +115.0 deg
#   *_calf_joint:   [-156, -48] deg -> -102.0 deg
_FRONT_THIGH_MID_RAD = math.radians(55.00107955932617)
_REAR_THIGH_MID_RAD = math.radians(115.00121784210205)
_CALF_MID_RAD = math.radians(-101.99966430664062)

GO2_UE_DEFAULT_JOINT_POS: dict[str, float] = {
    "FL_hip_joint": 0.1,
    "FR_hip_joint": -0.1,
    "RL_hip_joint": 0.1,
    "RR_hip_joint": -0.1,
    "FL_thigh_joint": 0.8 - _FRONT_THIGH_MID_RAD,
    "FR_thigh_joint": 0.8 - _FRONT_THIGH_MID_RAD,
    "RL_thigh_joint": 1.0 - _REAR_THIGH_MID_RAD,
    "RR_thigh_joint": 1.0 - _REAR_THIGH_MID_RAD,
    "FL_calf_joint": -1.5 - _CALF_MID_RAD,
    "FR_calf_joint": -1.5 - _CALF_MID_RAD,
    "RL_calf_joint": -1.5 - _CALF_MID_RAD,
    "RR_calf_joint": -1.5 - _CALF_MID_RAD,
}

GO2_CFG = RobotAssetCfg(
    name="go2",
    asset_path=GO2_ASSET_PATH,
    joint_names=GO2_JOINTS,
    body_names=GO2_BODIES,
    init_state=RobotInitStateCfg(
        root_height_m=GO2_RESET_HEIGHT_M,
        joint_pos=GO2_UE_DEFAULT_JOINT_POS,
    ),
    actuators=(
        ActuatorGroupCfg(
            joint_names=".*",
            coordinate="twist",
            target_mode="position",
            stiffness=25.0,
            damping=0.5,
            effort_limit=23.5,
            action_scale=0.25,
        ),
    ),
    observations=(
        ObsSelectorCfg(ObsType.JOINT_POSITION, joint_names=GO2_JOINTS, preserve_order=True),
        ObsSelectorCfg(ObsType.JOINT_VELOCITY, joint_names=GO2_JOINTS, preserve_order=True),
        ObsSelectorCfg(ObsType.BODY_POSE, body_names="base"),
        ObsSelectorCfg(ObsType.BODY_LINEAR_VELOCITY, body_names="base"),
        ObsSelectorCfg(ObsType.BODY_ANGULAR_VELOCITY, body_names="base"),
        ObsSelectorCfg(ObsType.GROUND_CLEARANCE, body_names="base"),
        ObsSelectorCfg(ObsType.CONTACT, body_names=("FL_calf", "FR_calf", "RL_calf", "RR_calf"), preserve_order=True),
        ObsSelectorCfg(
            ObsType.CONTACT_FORCE, body_names=("base", "FL_calf", "FR_calf", "RL_calf", "RR_calf"), preserve_order=True
        ),
    ),
    reset=(
        ResetTargetCfg(
            target_type=ResetTargetType.ROOT_POSE,
            lower=(0.0, 0.0, GO2_RESET_HEIGHT_M, 0.0, 0.0, 0.0, 1.0),
            upper=(0.0, 0.0, GO2_RESET_HEIGHT_M, 0.0, 0.0, 0.0, 1.0),
            stream_id="reset.go2.root_pose",
        ),
        ResetTargetCfg(
            target_type=ResetTargetType.JOINT_POSITION,
            joint_names=GO2_JOINTS,
            preserve_order=True,
            distribution_type="constant",
            lower=0.0,
            upper=0.0,
            stream_id="reset.go2.{joint}",
        ),
    ),
)
