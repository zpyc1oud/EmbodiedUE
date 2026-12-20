"""Core timing, robot-runtime, and provenance schema models for ``.onnx`` artifacts."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from types import MappingProxyType
from typing import Any, Final

from kinegen.core.config.robot_config import JOINT_AXES, actuator_unit
from kinegen.errors import ConfigError

from ._validation import _reject_unknown_keys, _require_mapping

_METADATA_KEYS: Final[frozenset[str]] = frozenset({"run_hash", "git_identity"})
_GIT_IDENTITY_KEYS: Final[frozenset[str]] = frozenset({"commit", "ref", "dirty"})
_ROBOT_RUNTIME_KEYS: Final[frozenset[str]] = frozenset({"actuators"})
_ACTUATOR_KEYS: Final[frozenset[str]] = frozenset(
    {
        "index",
        "target_mode",
        "unit",
        "coordinate",
        "axis",
        "joint",
        "stiffness",
        "damping",
        "effort_limit",
        "default_position",
    }
)
_TIMING_KEYS: Final[frozenset[str]] = frozenset({"physics_dt", "decimation_min", "decimation_max"})
_DECIMATION_INT32_MAX: Final[int] = 2**31 - 1


@dataclass(frozen=True, slots=True)
class ArtifactTiming:
    """Physics timing contract carried by a policy artifact."""

    physics_dt: float
    decimation_min: int
    decimation_max: int

    def __post_init__(self) -> None:
        if isinstance(self.physics_dt, bool) or not isinstance(self.physics_dt, (int, float)):
            raise ConfigError(
                "timing.physics_dt must be finite and positive",
                code="ARTIFACT_TIMING_INVALID",
                path="timing.physics_dt",
            )
        try:
            physics_dt = float(self.physics_dt)
        except (OverflowError, TypeError, ValueError) as exc:
            raise ConfigError(
                "timing.physics_dt must be finite and positive",
                code="ARTIFACT_TIMING_INVALID",
                path="timing.physics_dt",
            ) from exc
        if not math.isfinite(physics_dt) or physics_dt <= 0.0:
            raise ConfigError(
                "timing.physics_dt must be finite and positive",
                code="ARTIFACT_TIMING_INVALID",
                path="timing.physics_dt",
            )
        for name, value in (("decimation_min", self.decimation_min), ("decimation_max", self.decimation_max)):
            if type(value) is not int or not 1 <= value <= _DECIMATION_INT32_MAX:
                raise ConfigError(
                    f"timing.{name} must be a positive int32",
                    code="ARTIFACT_TIMING_INVALID",
                    path=f"timing.{name}",
                )
        if self.decimation_min > self.decimation_max:
            raise ConfigError(
                "timing.decimation_min must not exceed decimation_max",
                code="ARTIFACT_TIMING_INVALID",
                path="timing",
            )
        if not math.isfinite(physics_dt * self.decimation_max):
            raise ConfigError(
                "timing physics interval must be finite",
                code="ARTIFACT_TIMING_INVALID",
                path="timing",
            )
        object.__setattr__(self, "physics_dt", physics_dt)

    @property
    def dt_min(self) -> float:
        return self.physics_dt * self.decimation_min

    @property
    def dt_max(self) -> float:
        return self.physics_dt * self.decimation_max

    def to_json(self) -> dict[str, Any]:
        return {
            "physics_dt": self.physics_dt,
            "decimation_min": self.decimation_min,
            "decimation_max": self.decimation_max,
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any]) -> ArtifactTiming:
        mapping = _require_mapping(payload, path="timing")
        _reject_unknown_keys(mapping, _TIMING_KEYS, path="timing")
        missing = _TIMING_KEYS.difference(mapping)
        if missing:
            raise ConfigError(
                f"timing is missing required fields: {sorted(missing)}",
                code="ARTIFACT_TIMING_INVALID",
                path="timing",
            )
        try:
            return cls(
                physics_dt=mapping["physics_dt"],
                decimation_min=mapping["decimation_min"],
                decimation_max=mapping["decimation_max"],
            )
        except ConfigError:
            raise
        except (TypeError, ValueError, OverflowError) as exc:
            raise ConfigError(
                "timing contains invalid values",
                code="ARTIFACT_TIMING_INVALID",
                path="timing",
            ) from exc


@dataclass(frozen=True, slots=True)
class RobotRuntimeActuator:
    """Actuator drive parameters for deployment (no topology name table).

    Joint names here are the reflected part names used by
    ``robot.joint.<part>.*`` field selectors — the same names the UE runtime
    selects by. Observations are *not* listed here; they come from the
    observation plan's ``state_requirements``.
    """

    index: int
    joint: str
    target_mode: str
    unit: str
    coordinate: str
    axis: str
    stiffness: float
    damping: float
    effort_limit: float
    default_position: float

    def __post_init__(self) -> None:
        path = f"robot_runtime.actuators[{self.index}]"

        def invalid(field: str) -> ConfigError:
            return ConfigError(
                f"invalid actuator binding at {path}.{field}", code="ARTIFACT_TYPE_MISMATCH", path=f"{path}.{field}"
            )

        if type(self.index) is not int or self.index < 0:
            raise invalid("index")
        if not isinstance(self.coordinate, str) or self.coordinate not in JOINT_AXES:
            raise invalid("coordinate")
        if self.axis != JOINT_AXES[self.coordinate]:
            raise invalid("axis")
        if self.target_mode not in ("position", "effort"):
            raise invalid("target_mode")
        if self.unit != actuator_unit(self.coordinate, self.target_mode):
            raise invalid("unit")
        if not isinstance(self.joint, str) or not self.joint or self.joint.casefold() == "none":
            raise ConfigError(
                "actuator joint must be a non-empty string",
                code="ARTIFACT_TYPE_MISMATCH",
                path="robot_runtime.actuators.joint",
            )
        for name, value in (
            ("stiffness", self.stiffness),
            ("damping", self.damping),
            ("effort_limit", self.effort_limit),
            ("default_position", self.default_position),
        ):
            if type(value) not in {int, float} or isinstance(value, bool):
                raise ConfigError(
                    f"actuator {name} must be a number",
                    code="ARTIFACT_TYPE_MISMATCH",
                    path=f"robot_runtime.actuators.{name}",
                )
            if not (value == value) or value in (float("inf"), float("-inf")):
                raise ConfigError(
                    f"actuator {name} must be finite",
                    code="ARTIFACT_TYPE_MISMATCH",
                    path=f"robot_runtime.actuators.{name}",
                )
            object.__setattr__(self, name, float(value))
        if self.stiffness < 0 or (self.target_mode == "position") != (self.stiffness > 0):
            raise invalid("stiffness")
        if self.damping < 0 or (self.target_mode == "effort" and self.damping == 0):
            raise invalid("damping")
        if self.effort_limit <= 0:
            raise invalid("effort_limit")

    def to_json(self) -> dict[str, Any]:
        return {
            "index": self.index,
            "joint": self.joint,
            "coordinate": self.coordinate,
            "axis": self.axis,
            "target_mode": self.target_mode,
            "unit": self.unit,
            "stiffness": self.stiffness,
            "damping": self.damping,
            "effort_limit": self.effort_limit,
            "default_position": self.default_position,
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str) -> RobotRuntimeActuator:
        mapping = _require_mapping(payload, path=path)
        _reject_unknown_keys(mapping, _ACTUATOR_KEYS, path=path)
        for key in _ACTUATOR_KEYS:
            if key not in mapping:
                raise ConfigError(
                    f"missing required field '{key}'",
                    code="ARTIFACT_MISSING_FIELD",
                    path=f"{path}.{key}",
                )
        if type(mapping["index"]) is not int or mapping["index"] < 0:
            raise ConfigError(
                f"invalid actuator binding at {path}.index", code="ARTIFACT_TYPE_MISMATCH", path=f"{path}.index"
            )
        return cls(
            index=mapping["index"],
            joint=mapping["joint"],
            coordinate=mapping["coordinate"],
            axis=mapping["axis"],
            target_mode=mapping["target_mode"],
            unit=mapping["unit"],
            stiffness=mapping["stiffness"],
            damping=mapping["damping"],
            effort_limit=mapping["effort_limit"],
            default_position=mapping["default_position"],
        )


@dataclass(frozen=True, slots=True)
class RobotRuntime:
    """Deployment robot-runtime segment: actuator parameters only."""

    actuators: tuple[RobotRuntimeActuator, ...]

    def __post_init__(self) -> None:
        object.__setattr__(self, "actuators", tuple(self.actuators))
        seen: set[str] = set()
        for i, actuator in enumerate(self.actuators):
            if actuator.index != i or actuator.joint.casefold() in seen:
                field = "index" if actuator.index != i else "joint"
                raise ConfigError(
                    f"invalid ordered actuator binding at robot_runtime.actuators[{i}].{field}",
                    code="ARTIFACT_TYPE_MISMATCH",
                    path=f"robot_runtime.actuators[{i}].{field}",
                )
            seen.add(actuator.joint.casefold())
        if not self.actuators:
            raise ConfigError(
                "robot_runtime.actuators must be a non-empty list",
                code="ARTIFACT_TYPE_MISMATCH",
                path="robot_runtime.actuators",
            )

    def to_json(self) -> dict[str, Any]:
        return {"actuators": [actuator.to_json() for actuator in self.actuators]}

    @classmethod
    def from_json(cls, payload: Mapping[str, Any]) -> RobotRuntime:
        mapping = _require_mapping(payload, path="robot_runtime")
        _reject_unknown_keys(mapping, _ROBOT_RUNTIME_KEYS, path="robot_runtime")
        if "actuators" not in mapping:
            raise ConfigError(
                "missing required field 'actuators'",
                code="ARTIFACT_MISSING_FIELD",
                path="robot_runtime.actuators",
            )
        raw = mapping["actuators"]
        if not isinstance(raw, list) or not raw:
            raise ConfigError(
                "robot_runtime.actuators must be a non-empty list",
                code="ARTIFACT_TYPE_MISMATCH",
                path="robot_runtime.actuators",
            )
        actuators = tuple(
            RobotRuntimeActuator.from_json(entry, path=f"robot_runtime.actuators[{index}]")
            for index, entry in enumerate(raw)
        )
        return cls(actuators=actuators)


@dataclass(frozen=True, slots=True)
class ArtifactMetadata:
    """Audit metadata carried with a policy artifact.

    Reuses the manifest identity shape: a run hash (SHA-256 hex of the
    canonical manifest identity) plus ``git_identity`` with ``commit`` /
    ``ref`` / ``dirty`` — the same fields ``RunManifest`` and
    ``capture_git_identity`` produce.
    """

    run_hash: str
    git_identity: Mapping[str, object]

    def __post_init__(self) -> None:
        if not isinstance(self.run_hash, str) or not self.run_hash:
            raise ConfigError(
                "run_hash must be a non-empty string",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.run_hash",
            )
        identity = self.git_identity
        if not isinstance(identity, Mapping):
            raise ConfigError(
                "git_identity must be a mapping",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity",
            )
        missing = _GIT_IDENTITY_KEYS.difference(identity)
        if missing:
            raise ConfigError(
                f"git identity is missing required fields: {sorted(missing)}",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity",
            )
        unknown = set(identity).difference(_GIT_IDENTITY_KEYS)
        if unknown:
            raise ConfigError(
                f"git identity has unknown fields: {sorted(unknown)}",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity",
            )
        commit = identity["commit"]
        ref = identity["ref"]
        dirty = identity["dirty"]
        if not isinstance(commit, str) or not commit:
            raise ConfigError(
                "git identity commit must be a non-empty string",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity.commit",
            )
        if not isinstance(ref, str) or not ref:
            raise ConfigError(
                "git identity ref must be a non-empty string",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity.ref",
            )
        if not isinstance(dirty, bool):
            raise ConfigError(
                "git identity dirty must be a boolean",
                code="ARTIFACT_METADATA_INVALID",
                path="metadata.git_identity.dirty",
            )
        object.__setattr__(
            self,
            "git_identity",
            MappingProxyType({"commit": commit, "ref": ref, "dirty": dirty}),
        )

    def to_json(self) -> dict[str, Any]:
        return {
            "run_hash": self.run_hash,
            "git_identity": {
                "commit": self.git_identity["commit"],
                "ref": self.git_identity["ref"],
                "dirty": self.git_identity["dirty"],
            },
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any]) -> ArtifactMetadata:
        mapping = _require_mapping(payload, path="metadata")
        _reject_unknown_keys(mapping, _METADATA_KEYS, path="metadata")
        if "run_hash" not in mapping:
            raise ConfigError(
                "missing required field 'run_hash'",
                code="ARTIFACT_MISSING_FIELD",
                path="metadata.run_hash",
            )
        if "git_identity" not in mapping:
            raise ConfigError(
                "missing required field 'git_identity'",
                code="ARTIFACT_MISSING_FIELD",
                path="metadata.git_identity",
            )
        return cls(run_hash=mapping["run_hash"], git_identity=mapping["git_identity"])
