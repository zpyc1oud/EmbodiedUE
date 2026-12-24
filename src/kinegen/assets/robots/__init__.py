from __future__ import annotations

from types import MappingProxyType

from ...core.config.robot import RobotConfig
from ...errors import ConfigError
from .base import (
    ActuatorGroupCfg,
    ObsSelectorCfg,
    ResetTargetCfg,
    RobotAssetCfg,
    RobotInitStateCfg,
    replace_actuators,
)
from .cartpole import CARTPOLE_ASSET_PATH, CARTPOLE_ASSET_REF, CARTPOLE_CFG
from .g1 import G1_ASSET_PATH, G1_ASSET_REF, G1_CFG
from .go2 import GO2_ASSET_PATH, GO2_ASSET_REF, GO2_CFG
from .phantomx import PHANTOMX_ASSET_PATH, PHANTOMX_ASSET_REF, PHANTOMX_CFG

ROBOT_ASSETS = MappingProxyType(
    {
        CARTPOLE_ASSET_REF: CARTPOLE_CFG,
        G1_ASSET_REF: G1_CFG,
        GO2_ASSET_REF: GO2_CFG,
        PHANTOMX_ASSET_REF: PHANTOMX_CFG,
    }
)


def get_robot_asset(reference: str) -> RobotAssetCfg:
    asset = ROBOT_ASSETS.get(reference)
    if asset is None:
        available = ", ".join(sorted(ROBOT_ASSETS))
        raise ConfigError(
            f"unknown robot asset declaration {reference!r}; available: {available}",
            code="ROBOT_ASSET_NOT_FOUND",
            path="robot.asset",
        )
    return asset


def load_robot_asset(reference: str) -> RobotConfig:
    return get_robot_asset(reference).to_robot_config()


__all__ = [
    "ActuatorGroupCfg",
    "CARTPOLE_ASSET_PATH",
    "CARTPOLE_ASSET_REF",
    "CARTPOLE_CFG",
    "G1_ASSET_PATH",
    "G1_ASSET_REF",
    "G1_CFG",
    "GO2_ASSET_PATH",
    "GO2_ASSET_REF",
    "GO2_CFG",
    "ObsSelectorCfg",
    "PHANTOMX_ASSET_PATH",
    "PHANTOMX_ASSET_REF",
    "PHANTOMX_CFG",
    "ResetTargetCfg",
    "RobotAssetCfg",
    "RobotInitStateCfg",
    "ROBOT_ASSETS",
    "get_robot_asset",
    "load_robot_asset",
    "replace_actuators",
]
