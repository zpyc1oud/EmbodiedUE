from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, field
from enum import StrEnum
from pathlib import Path
from types import MappingProxyType
from typing import Any

from ...errors import ConfigError
from ..inputs import InputSpec
from .robot import RobotConfig

DECIMATION_INT32_MIN = 1
DECIMATION_INT32_MAX = 2**31 - 1


def validate_decimation_int32_range(decimation: Sequence[int], *, path: str = "worker.decimation") -> None:
    if any(type(value) is not int or not DECIMATION_INT32_MIN <= value <= DECIMATION_INT32_MAX for value in decimation):
        raise ConfigError(
            "worker.decimation endpoints must fit int32",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )


def _empty_mapping() -> Mapping[str, object]:
    return MappingProxyType({})


def _freeze_value(value: Any) -> Any:
    if isinstance(value, Mapping):
        return MappingProxyType({str(key): _freeze_value(item) for key, item in value.items()})
    if isinstance(value, (list, tuple)):
        return tuple(_freeze_value(item) for item in value)
    return value


class LaunchMode(StrEnum):
    LAUNCH = "launch"
    ATTACH = "attach"


class PresentationMode(StrEnum):
    NONE = "none"
    VIEWPORT = "viewport"
    GAMEPLAY = "gameplay"


@dataclass(frozen=True, slots=True)
class ProtocolRequirements:
    major: int = 2
    min_minor: int = 0
    max_minor: int = 0


@dataclass(frozen=True, slots=True)
class SessionConfig:
    mode: LaunchMode = LaunchMode.LAUNCH
    worker_executable: Path | None = None
    worker_args: tuple[str, ...] = ()
    map_path: str = "/Engine/Maps/Entry"
    host: str = "127.0.0.1"
    port: int = 0
    connect_timeout_s: float = 120.0
    request_timeout_s: float = 120.0
    presentation_mode: PresentationMode = PresentationMode.NONE
    protocol: ProtocolRequirements = field(default_factory=ProtocolRequirements)


@dataclass(frozen=True, slots=True)
class WorkerConfig:
    slot_count: int = 1
    physics_dt: float = 1.0 / 60.0
    decimation: tuple[int, int] = (1, 1)
    environment_id: str = ""
    robot_id: str = ""
    environment_config: Mapping[str, object] = field(default_factory=_empty_mapping)
    robot_config: Mapping[str, object] = field(
        default_factory=_empty_mapping,
        metadata={"user_configurable": False},
    )
    robot_asset_path: str = field(default="", metadata={"user_configurable": False})
    robot_config_path: Path | None = field(default=None, metadata={"user_configurable": False})
    robot_semantics: RobotConfig | None = field(
        default=None,
        metadata={"user_configurable": False},
    )
    terrain_config: Mapping[str, object] = field(default_factory=_empty_mapping)
    terrain_config_path: Path | None = field(default=None, metadata={"user_configurable": False})
    run_seed: int = 0
    inputs: tuple[InputSpec, ...] = ()

    def __post_init__(self) -> None:
        object.__setattr__(
            self,
            "inputs",
            tuple(item if isinstance(item, InputSpec) else InputSpec.from_mapping(item) for item in self.inputs),
        )
        object.__setattr__(self, "environment_config", _freeze_value(self.environment_config))
        object.__setattr__(self, "robot_config", _freeze_value(self.robot_config))
        object.__setattr__(self, "robot_semantics", _freeze_value(self.robot_semantics))
        object.__setattr__(self, "terrain_config", _freeze_value(self.terrain_config))


@dataclass(frozen=True, slots=True)
class DirectTaskConfig:
    state_requirements: tuple[str, ...] = ()
    action_schema: tuple[str, ...] = ()
    parameters: Mapping[str, object] = field(default_factory=_empty_mapping)
    max_episode_steps: int = 0
    max_episode_duration_s: float | None = None
    reference_dt_s: float | None = None
    slot_fault_reward: float = 0.0

    def __post_init__(self) -> None:
        object.__setattr__(self, "parameters", _freeze_value(self.parameters))


@dataclass(frozen=True, slots=True)
class RslRlRunnerConfig:
    rollout_length: int = 0
    max_iterations: int = 0
    device: str = "cpu"
    checkpoint: Path | None = None
    parameters: Mapping[str, object] = field(default_factory=_empty_mapping)

    def __post_init__(self) -> None:
        object.__setattr__(self, "parameters", _freeze_value(self.parameters))


@dataclass(frozen=True, slots=True)
class LoggingConfig:
    run_directory: Path = Path("runs")
    save_metrics: bool = True
    enable_perf_log: bool = False
    parameters: Mapping[str, object] = field(default_factory=_empty_mapping)

    def __post_init__(self) -> None:
        object.__setattr__(self, "parameters", _freeze_value(self.parameters))


@dataclass(frozen=True, slots=True)
class ResolvedRunConfig:
    task_id: str
    task_version: str
    session: SessionConfig
    worker: WorkerConfig
    task: DirectTaskConfig
    runner: RslRlRunnerConfig
    logging: LoggingConfig
    normalized_hash: str
