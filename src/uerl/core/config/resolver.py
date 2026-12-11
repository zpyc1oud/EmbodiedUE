"""Resolve user configuration at the Python input boundary."""

from __future__ import annotations

import json
import math
from collections.abc import Callable, Mapping
from dataclasses import fields, is_dataclass, replace
from enum import StrEnum
from pathlib import Path
from types import MappingProxyType
from typing import Any, Protocol, cast, get_args, get_origin, get_type_hints

from ...errors import BridgeProtocolError, ConfigError
from ..codec.frames import PROTOCOL
from ..inputs import InputSpec
from ._coercion import is_strict_int, is_union_origin, read_dataclass_field, tuple_element_types
from .canonical import canonical_json, sha256_hex, to_jsonable
from .models import (
    DECIMATION_INT32_MAX,
    DECIMATION_INT32_MIN,
    DirectTaskConfig,
    LoggingConfig,
    ResolvedRunConfig,
    RslRlRunnerConfig,
    SessionConfig,
    WorkerConfig,
)
from .snapshot import decode_worker_args
from .terrain_spec import parse_terrain_config


class ConfigRegistration(Protocol):
    """Provide per-Run typed factories consumed by the Resolver.

    Every factory call creates a partition for one immutable
    ``ResolvedRunConfig``; the Resolver never mutates the registry's
    registration in place.
    """

    @property
    def task_version(self) -> str:
        """Return the registered Task version used for this Run."""
        ...

    @property
    def environment_id(self) -> str:
        """Return the authoritative UE Environment binding."""
        ...

    @property
    def robot_id(self) -> str:
        """Return the authoritative UE Robot binding."""
        ...

    @property
    def worker_config_factory(self) -> Callable[[], WorkerConfig]:
        """Return a factory for one fresh Worker Config partition."""
        ...

    @property
    def task_config_factory(self) -> Callable[[], DirectTaskConfig]:
        """Return a factory for one fresh DirectTask Config partition."""
        ...

    @property
    def runner_config_factory(self) -> Callable[[], RslRlRunnerConfig]:
        """Return a factory for one fresh Python runner Config partition."""
        ...

    @property
    def session_config(self) -> SessionConfig:
        """Return immutable Session endpoint and ownership defaults."""
        ...

    @property
    def logging_config(self) -> LoggingConfig:
        """Return immutable Run evidence and logging defaults."""
        ...


class RegistrationSource(Protocol):
    """Resolve a registered Task ID into typed configuration defaults."""

    def resolve(self, task_id: str) -> ConfigRegistration:
        """Return the registration for a user-supplied Task ID.

        Args:
            task_id: Stable, non-empty Task identifier selected by the caller.

        Returns:
            The unique typed registration for that identifier.

        Raises:
            RegistryError: If the identifier is unknown in the registration
                source.
        """


class RunConfigResolver:
    """Resolve typed defaults and user overrides into one immutable Run config."""

    def __init__(self, registry: RegistrationSource) -> None:
        """Bind the Resolver to one explicit registration source.

        Args:
            registry: Registry seam used to resolve the stable Task ID. Runtime
                module discovery is outside this class.
        """

        self._registry = registry

    def resolve(self, task_id: str, overrides: Mapping[str, str] | None = None) -> ResolvedRunConfig:
        """Resolve a registered Task and apply point-path overrides once.

        Args:
            task_id: Stable non-empty Task ID used to select typed defaults.
            overrides: Optional mapping from dotted dataclass/mapping paths to
                string boundary values. Each path is parsed and coerced exactly
                once; ``normalized_hash`` is not user-overridable.

        Returns:
            A new immutable configuration with validated values and a canonical
            ``normalized_hash`` covering every resolved field.

        Raises:
            ConfigError: If an override path is invalid, a value cannot be
                coerced, or a boundary invariant fails.
            RegistryError: If the registration source rejects the Task ID.

        Side effects:
            None on the registry or input mapping. The returned nested mappings
            are frozen for the lifetime of the Run.
        """

        if not task_id:
            raise ConfigError("Task ID must not be empty", code="EMPTY_TASK_ID", path="task_id")

        registration = self._registry.resolve(task_id)
        config = ResolvedRunConfig(
            task_id=task_id,
            task_version=registration.task_version,
            session=registration.session_config,
            worker=registration.worker_config_factory(),
            task=registration.task_config_factory(),
            runner=registration.runner_config_factory(),
            logging=registration.logging_config,
            normalized_hash="",
        )

        for path, raw_value in (overrides or {}).items():
            config = _replace_path(config, path.split("."), raw_value, path)

        _validate_registered_binding(config, registration)
        _validate_boundary_values(config)
        normalized_hash = _hash_config(config)
        return replace(config, normalized_hash=normalized_hash)


def _replace_path(current: Any, parts: list[str], raw_value: str, path: str) -> Any:
    if not parts or any(not part for part in parts):
        raise ConfigError("Override path must not be empty", code="INVALID_OVERRIDE_PATH", path=path)

    if isinstance(current, Mapping):
        key = parts[0]
        if key not in current:
            raise ConfigError("Unknown override path", code="UNKNOWN_OVERRIDE_PATH", path=path)
        values = dict(current)
        if len(parts) == 1:
            values[key] = _parse_dynamic_value(raw_value)
        else:
            values[key] = _replace_path(values[key], parts[1:], raw_value, path)
        return MappingProxyType(values)

    if not is_dataclass(current):
        raise ConfigError(
            "Override path does not address a configurable value",
            code="INVALID_OVERRIDE_PATH",
            path=path,
        )

    config_fields = {item.name: item for item in fields(current)}
    field_names = set(config_fields)
    name = parts[0]
    if name not in field_names or (type(current) is ResolvedRunConfig and name == "normalized_hash"):
        raise ConfigError("Unknown override path", code="UNKNOWN_OVERRIDE_PATH", path=path)

    child = read_dataclass_field(current, name)
    if len(parts) == 1:
        if config_fields[name].metadata.get("user_configurable") is False:
            raise ConfigError(
                "configuration field is derived and cannot be overridden",
                code="DERIVED_FIELD_OVERRIDE",
                path=path,
            )
        annotation = get_type_hints(type(current))[name]
        return _replace_dataclass(current, {name: _coerce_value(annotation, raw_value, path)})

    return _replace_dataclass(current, {name: _replace_path(child, parts[1:], raw_value, path)})


def _replace_dataclass(current: Any, changes: dict[str, Any]) -> Any:
    return replace(current, **changes)


def _coerce_str_enum(annotation: type[StrEnum], raw_value: str, path: str) -> StrEnum:
    try:
        return annotation(raw_value)
    except ValueError as exc:
        raise ConfigError("Invalid enum value", code="INVALID_ENUM", path=path) from exc


def _coerce_path_override(raw_value: str, _path: str) -> Path:
    return Path(raw_value)


def _coerce_bool_override(raw_value: str, path: str) -> bool:
    lowered = raw_value.lower()
    if lowered in {"true", "1"}:
        return True
    if lowered in {"false", "0"}:
        return False
    raise ConfigError("Expected a boolean", code="INVALID_TYPE", path=path)


def _coerce_int_override(raw_value: Any, path: str) -> int:
    try:
        if isinstance(raw_value, (bool, float)):
            raise ValueError
        return int(raw_value)
    except (TypeError, ValueError) as exc:
        raise ConfigError("Expected an integer", code="INVALID_TYPE", path=path) from exc


def _coerce_float_override(raw_value: Any, path: str) -> float:
    try:
        float_value = float(raw_value)
    except ValueError as exc:
        raise ConfigError("Expected a float", code="INVALID_TYPE", path=path) from exc
    if not math.isfinite(float_value):
        raise ConfigError("Expected a finite float", code="INVALID_TYPE", path=path)
    return float_value


def _coerce_str_override(raw_value: str, _path: str) -> str:
    return raw_value


_SCALAR_COERCERS: dict[type[Any], Callable[[Any, str], Any]] = {
    Path: _coerce_path_override,
    bool: _coerce_bool_override,
    int: _coerce_int_override,
    float: _coerce_float_override,
    str: _coerce_str_override,
}


def _coerce_tuple_override(annotation: Any, raw_value: str, path: str) -> tuple[Any, ...]:
    if path == "session.worker_args":
        try:
            return tuple(decode_worker_args(raw_value, path=path))
        except ConfigError as exc:
            raise ConfigError("Expected a YAML list of strings", code="INVALID_TYPE", path=path) from exc
    try:
        value = json.loads(raw_value)
    except json.JSONDecodeError as exc:
        raise ConfigError("Expected a JSON array", code="INVALID_TYPE", path=path) from exc
    if not isinstance(value, list):
        raise ConfigError("Expected a JSON array", code="INVALID_TYPE", path=path)
    element_types = tuple_element_types(annotation, len(value))
    if element_types is None:
        raise ConfigError("Expected an array with the declared length", code="INVALID_TYPE", path=path)
    if any(expected is int and not is_strict_int(item) for expected, item in zip(element_types, value, strict=True)):
        raise ConfigError("Expected integer array elements", code="INVALID_TYPE", path=path)
    return tuple(
        _coerce_value(expected, item, f"{path}[{index}]")
        for index, (expected, item) in enumerate(zip(element_types, value, strict=True))
    )


def _coerce_mapping_override(raw_value: str, path: str) -> MappingProxyType[str, Any]:
    value = _parse_dynamic_value(raw_value)
    if not isinstance(value, dict):
        raise ConfigError("Expected a JSON object", code="INVALID_TYPE", path=path)
    return MappingProxyType(value)


def _coerce_value(annotation: Any, raw_value: str, path: str) -> Any:
    if annotation is InputSpec:
        if isinstance(raw_value, Mapping):
            return InputSpec.from_mapping(raw_value)
        raise ConfigError("expected a mapping", path="input", code="INPUT_CONTRACT_INVALID")

    origin = get_origin(annotation)
    if is_union_origin(origin):
        non_none = [arg for arg in get_args(annotation) if arg is not type(None)]
        return _coerce_value(non_none[0], raw_value, path)

    if isinstance(annotation, type) and issubclass(annotation, StrEnum):
        return _coerce_str_enum(annotation, raw_value, path)

    scalar_coercer = _SCALAR_COERCERS.get(annotation)
    if scalar_coercer is not None:
        return scalar_coercer(raw_value, path)

    if origin is tuple:
        return _coerce_tuple_override(annotation, raw_value, path)
    if origin is Mapping:
        return _coerce_mapping_override(raw_value, path)

    raise ConfigError("Unsupported override type", code="INVALID_TYPE", path=path)


def _parse_dynamic_value(raw_value: str) -> Any:
    try:
        return json.loads(raw_value)
    except json.JSONDecodeError:
        return raw_value


def _validate_boundary_values(config: ResolvedRunConfig) -> None:
    if config.runner.max_iterations < 1:
        raise ConfigError(
            "max_iterations must be positive",
            code="INVALID_RUNNER_CONFIG",
            path="runner.max_iterations",
        )
    if config.worker.slot_count < 1:
        raise ConfigError("slot_count must be positive", code="INVALID_WORKER_CONFIG", path="worker.slot_count")
    if config.worker.physics_dt <= 0 or not math.isfinite(config.worker.physics_dt):
        raise ConfigError(
            "physics_dt must be finite and positive",
            code="INVALID_WORKER_CONFIG",
            path="worker.physics_dt",
        )
    decimation = config.worker.decimation
    if (
        not isinstance(decimation, tuple)
        or len(decimation) != 2
        or any(type(value) is not int for value in decimation)
        or any(value < DECIMATION_INT32_MIN or value > DECIMATION_INT32_MAX for value in decimation)
        or decimation[0] > decimation[1]
    ):
        raise ConfigError(
            "decimation must be an ordered pair of positive int32 values",
            code="INVALID_WORKER_CONFIG",
            path="worker.decimation",
        )
    if config.task.max_episode_steps < 0:
        raise ConfigError(
            "max_episode_steps must be non-negative",
            code="INVALID_TASK_CONFIG",
            path="task.max_episode_steps",
        )
    if not math.isfinite(config.task.slot_fault_reward):
        raise ConfigError(
            "slot_fault_reward must be finite",
            code="INVALID_TASK_CONFIG",
            path="task.slot_fault_reward",
        )
    if (
        not math.isfinite(config.session.connect_timeout_s)
        or not math.isfinite(config.session.request_timeout_s)
        or config.session.connect_timeout_s <= 0
        or config.session.request_timeout_s <= 0
    ):
        raise ConfigError("timeouts must be positive", code="INVALID_SESSION_CONFIG", path="session")
    if not 0 <= config.session.port <= 65535:
        raise ConfigError("port must be between 0 and 65535", code="INVALID_SESSION_CONFIG", path="session.port")
    if not config.session.map_path.startswith("/") or "\\" in config.session.map_path or "." in config.session.map_path:
        raise ConfigError(
            "map_path must be a UE long package name such as /Game/Maps/Training",
            code="INVALID_MAP_PATH",
            path="session.map_path",
        )
    if config.session.protocol.major != PROTOCOL[0]:
        raise ConfigError(
            f"protocol major must be {PROTOCOL[0]}",
            code="INVALID_SESSION_CONFIG",
            path="session.protocol.major",
        )
    if config.session.protocol.min_minor > config.session.protocol.max_minor:
        raise ConfigError(
            "protocol minor range is invalid",
            code="INVALID_SESSION_CONFIG",
            path="session.protocol",
        )
    if config.worker.run_seed < 0:
        raise ConfigError("run_seed must be non-negative", code="INVALID_WORKER_CONFIG", path="worker.run_seed")
    if config.worker.robot_asset_path and (
        not config.worker.robot_asset_path.startswith("/") or "\\" in config.worker.robot_asset_path
    ):
        raise ConfigError(
            "robot_asset_path must be a UE object path beginning with '/'",
            code="INVALID_ROBOT_ASSET_PATH",
            path="worker.robot_asset_path",
        )
    _validate_terrain_config(config.worker.terrain_config)
    if any(not math.isfinite(config.worker.physics_dt * value) for value in decimation):
        raise ConfigError("physics step must be finite", code="INVALID_WORKER_CONFIG", path="worker")


def _validate_terrain_config(terrain_config: Mapping[str, object]) -> None:
    """Validate the Python-owned terrain object before INIT projection."""

    if not terrain_config:
        return
    try:
        parse_terrain_config(cast(Mapping[str, object], to_jsonable(terrain_config)), path="worker.terrain_config")
    except ConfigError as exc:
        raise ConfigError(
            str(exc),
            code="INVALID_TERRAIN_CONFIG",
            path=exc.path or "worker.terrain_config",
        ) from exc


def _validate_registered_binding(
    config: ResolvedRunConfig,
    registration: ConfigRegistration,
) -> None:
    """Keep a Run bound to the physical pair selected by its Task registration."""

    if config.worker.environment_id != registration.environment_id:
        raise ConfigError(
            "environment_id is fixed by the Task registration",
            code="REGISTERED_BINDING_OVERRIDE",
            path="worker.environment_id",
        )
    if config.worker.robot_id != registration.robot_id:
        raise ConfigError(
            "robot_id is fixed by the Task registration",
            code="REGISTERED_BINDING_OVERRIDE",
            path="worker.robot_id",
        )


def _hash_config(config: ResolvedRunConfig) -> str:
    payload: dict[str, Any] = _to_jsonable(config)
    payload.pop("normalized_hash")
    try:
        return sha256_hex(canonical_json(payload))
    except BridgeProtocolError as exc:
        raise ConfigError("Config contains a non-canonical value", code="INVALID_CONFIG") from exc


def _to_jsonable(value: Any) -> Any:
    return to_jsonable(value)
