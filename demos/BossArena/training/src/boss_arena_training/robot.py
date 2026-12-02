"""10.0x Giant PhantomX Boss robot asset, terrain ray sensor, and worker setup."""

from __future__ import annotations

from dataclasses import replace

from uerl.assets.robots.base import (
    ActuatorGroupCfg,
    ResetTargetCfg,
    RobotAssetCfg,
    RobotInitStateCfg,
)
from uerl.assets.robots.phantomx import PHANTOMX_CFG, PHANTOMX_FEET, PHANTOMX_JOINTS
from uerl.core.config import WorkerConfig
from uerl.core.config.robot import ResetTargetType, RobotSpec
from uerl.core.inputs import InputSpec, RayGroundFactory
from uerl.core.mdp.terms import ObservationCfg, ObsGroupCfg, ObsTermCfg
from uerl.tasks.phantomx import PHANTOMX_ENVIRONMENT_ID, PHANTOMX_ROBOT_ID
from uerl.tasks.phantomx.composed import build_phantomx_observation_cfg

BOSS10X_ASSET_PATH = "/Game/BossDemo/Robot/SK_PhantomX_Boss.SK_PhantomX_Boss"
BOSS10X_MAP_PATH = "/Game/BossDemo/Maps/L_BossArena"
BOSS10X_ROOT_HEIGHT_M = 1.85
BOSS10X_TARGET_CLEARANCE_M = 1.35
BOSS10X_GAIT_CONTACT_THRESHOLD_N = 300.0
BOSS10X_BASE_CONTACT_THRESHOLD_N = 2500.0

BOSS10X_RAY_OFFSETS_M: tuple[tuple[float, float], ...] = tuple(
    (float(x), float(y))
    for x in (-4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0)
    for y in (-4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0)
)

BOSS10X_TERRAIN_SCAN_INPUT = InputSpec(
    name="boss_terrain_scan",
    provider_id="uerl.ray_ground",
    provider_version=1,
    attachment="root",
    scene_bindings=("ground",),
    parameters={
        "offsets_m": BOSS10X_RAY_OFFSETS_M,
        "start_height_m": 10.0,
        "end_depth_m": 12.0,
        "alignment": "yaw",
        "output": "height",
    },
)
BOSS10X_TERRAIN_SCAN_RESOLVED = RayGroundFactory().validate(BOSS10X_TERRAIN_SCAN_INPUT)
BOSS10X_TERRAIN_FIELD_NAME = BOSS10X_TERRAIN_SCAN_RESOLVED.fields[0].name
BOSS10X_EXTRA_FIELD_WIDTHS: dict[str, int] = {
    BOSS10X_TERRAIN_FIELD_NAME: len(BOSS10X_RAY_OFFSETS_M),
}
BOSS10X_EXTRA_STATE_DESCRIPTORS = tuple(
    field.to_mapping() for field in BOSS10X_TERRAIN_SCAN_RESOLVED.fields
)

# Physically scaled from 1x PhantomX (S=10.0, M=1000x -> ~1562 kg) for 5.8 Chaos stability.
PHANTOMX_BOSS10X_CFG = RobotAssetCfg(
    name="phantomx_boss_10x",
    asset_path=BOSS10X_ASSET_PATH,
    joint_names=PHANTOMX_JOINTS,
    body_names=("base_link", *PHANTOMX_JOINTS),
    init_state=RobotInitStateCfg(
        root_height_m=BOSS10X_ROOT_HEIGHT_M,
        joint_pos={"c1_.*": 0.0, "thigh_.*": 0.15, "tibia_.*": -0.30},
    ),
    actuators=(
        ActuatorGroupCfg(
            joint_names=".*",
            target_mode="position",
            stiffness=100000.0,
            damping=6500.0,
            effort_limit=55000.0,
            action_scale=0.55,
        ),
    ),
    observations=PHANTOMX_CFG.observations,
    reset=(
        ResetTargetCfg(
            target_type=ResetTargetType.ROOT_POSE,
            lower=(0.0, 0.0, BOSS10X_ROOT_HEIGHT_M, 0.0, 0.0, 0.0, 1.0),
            upper=(0.0, 0.0, BOSS10X_ROOT_HEIGHT_M, 0.0, 0.0, 0.0, 1.0),
            stream_id="reset.phantomx_boss10x.root_pose",
        ),
        ResetTargetCfg(
            target_type=ResetTargetType.JOINT_POSITION,
            joint_names=".*",
            distribution_type="constant",
            lower=0.0,
            upper=0.0,
            stream_id="reset.phantomx_boss10x.{joint}",
        ),
    ),
)


def build_boss10x_observation_cfg(
    robot_spec: RobotSpec,
    *,
    gait_frequency_hz: float,
) -> ObservationCfg:
    """Build identical 175-dim policy observations using 10x ``uerl.ray_ground`` height scans."""

    obs_cfg = build_phantomx_observation_cfg(
        robot_spec,
        gait_frequency_hz=gait_frequency_hz,
    )
    policy_group = obs_cfg.groups["policy"]
    terms = dict(policy_group.terms)
    terms["terrain"] = ObsTermCfg(
        op="select",
        params={"field": BOSS10X_TERRAIN_FIELD_NAME},
    )
    updated_group = ObsGroupCfg(
        terms=terms,
        concatenate=policy_group.concatenate,
        members=policy_group.members,
    )
    return replace(obs_cfg, groups={**obs_cfg.groups, "policy": updated_group})


def create_boss10x_worker_config(*, slot_count: int = 64) -> WorkerConfig:
    """Spawn 64 slots across the inner OvergrownFactory courtyard of ``L_BossArena``."""

    columns = 8
    spacing_x = 4.2
    spacing_y = 4.2
    origin_x = -13.0
    origin_y = -15.4
    return WorkerConfig(
        slot_count=slot_count,
        physics_dt=0.005,
        decimation=(1, 7),
        environment_id=PHANTOMX_ENVIRONMENT_ID,
        robot_id=PHANTOMX_ROBOT_ID,
        environment_config={
            "environment.spacing_x_m": spacing_x,
            "environment.spacing_y_m": spacing_y,
            "environment.columns": float(columns),
            "environment.origin_x_m": origin_x,
            "environment.origin_y_m": origin_y,
            "environment.trace_start_z_m": 10.0,
            "environment.trace_depth_m": 20.0,
        },
        robot_asset_path=BOSS10X_ASSET_PATH,
        robot_config_path=None,
        robot_semantics=PHANTOMX_BOSS10X_CFG.to_robot_config(),
        robot_config={},
        terrain_config={},
        inputs=(BOSS10X_TERRAIN_SCAN_INPUT,),
        run_seed=0,
    )


__all__ = [
    "BOSS10X_ASSET_PATH",
    "BOSS10X_BASE_CONTACT_THRESHOLD_N",
    "BOSS10X_EXTRA_FIELD_WIDTHS",
    "BOSS10X_EXTRA_STATE_DESCRIPTORS",
    "BOSS10X_GAIT_CONTACT_THRESHOLD_N",
    "BOSS10X_MAP_PATH",
    "BOSS10X_RAY_OFFSETS_M",
    "BOSS10X_ROOT_HEIGHT_M",
    "BOSS10X_TARGET_CLEARANCE_M",
    "BOSS10X_TERRAIN_FIELD_NAME",
    "BOSS10X_TERRAIN_SCAN_INPUT",
    "PHANTOMX_BOSS10X_CFG",
    "PHANTOMX_FEET",
    "build_boss10x_observation_cfg",
    "create_boss10x_worker_config",
]
