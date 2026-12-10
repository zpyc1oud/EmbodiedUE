"""Expose minimal public types without eagerly loading the training runtime."""

from importlib import import_module
from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from .core.config import ResolvedRunConfig, RobotConfig, SessionConfig, load_robot_config
    from .core.direct import DirectTask, DirectTaskCfg, ManagerBasedTask, UERLDirectEnv
    from .errors import ConfigError, ProtocolError, RegistryError, SessionError, UERLError
    from .runtime.session import UERLSession, UERLSessionAdapter

_EXPORT_MODULES = {
    "ConfigError": ".errors",
    "DirectTask": ".core.direct",
    "DirectTaskCfg": ".core.direct",
    "ManagerBasedTask": ".core.direct",
    "ProtocolError": ".errors",
    "RegistryError": ".errors",
    "ResolvedRunConfig": ".core.config",
    "RobotConfig": ".core.config",
    "SessionConfig": ".core.config",
    "SessionError": ".errors",
    "UERLDirectEnv": ".core.direct",
    "UERLError": ".errors",
    "UERLSession": ".runtime.session",
    "UERLSessionAdapter": ".runtime.session",
    "load_robot_config": ".core.config",
}

__all__ = [
    "ConfigError",
    "DirectTask",
    "DirectTaskCfg",
    "ManagerBasedTask",
    "ProtocolError",
    "RegistryError",
    "ResolvedRunConfig",
    "RobotConfig",
    "SessionConfig",
    "SessionError",
    "UERLDirectEnv",
    "UERLError",
    "UERLSession",
    "UERLSessionAdapter",
    "load_robot_config",
]


def __getattr__(name: str) -> Any:
    """Load a public type only when it is requested and cache its exact object."""
    module = _EXPORT_MODULES.get(name)
    if module is None:
        raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
    value = getattr(import_module(module, __name__), name)
    globals()[name] = value
    return value


def __dir__() -> list[str]:
    return sorted(set(globals()) | set(__all__))
