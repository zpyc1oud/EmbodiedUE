"""Pure validation and ONNX-shape helpers for ``uerl.policy`` artifacts."""

from __future__ import annotations

import math
from collections.abc import Mapping, Sequence
from typing import Any, Final

import onnx
from onnx import ModelProto

from uerl.errors import ConfigError

SUPPORTED_CONTROL_UNITS: Final[frozenset[str]] = frozenset({"m/s", "rad/s", "m", "rad", "scalar"})


def _parse_onnx_model(onnx_bytes: bytes) -> ModelProto:
    try:
        model = onnx.load_model_from_string(onnx_bytes)
        onnx.checker.check_model(model)
    except Exception as exc:
        raise ConfigError(
            f"ONNX segment is not a valid model: {exc}",
            code="ARTIFACT_ONNX_INVALID",
            path="onnx",
        ) from exc
    return model


def _feature_dim(value_infos: Any, *, path: str) -> int:
    if not value_infos:
        raise ConfigError(
            f"ONNX graph has no {path.split('.')[-1]}",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
    dims = list(value_infos[0].type.tensor_type.shape.dim)
    if not dims:
        raise ConfigError(
            f"ONNX {path} has empty shape",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
    # Feature dim is the last axis; leading dims may be dynamic batch.
    feature = dims[-1]
    if feature.dim_value <= 0:
        raise ConfigError(
            f"ONNX {path} feature dim is not a positive static value",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
    return int(feature.dim_value)


def _require_mapping(value: Any, *, path: str) -> Mapping[str, Any]:
    if not isinstance(value, Mapping):
        label = path or "<root>"
        raise ConfigError(
            f"{label} must be a mapping",
            code="ARTIFACT_NOT_MAPPING",
            path=path or None,
        )
    return value


def _reject_unknown_keys(mapping: Mapping[str, Any], allowed: frozenset[str], *, path: str) -> None:
    for key in mapping:
        if key not in allowed:
            key_path = f"{path}.{key}" if path else str(key)
            raise ConfigError(
                f"unknown artifact key {key!r}",
                code="ARTIFACT_UNKNOWN_KEY",
                path=key_path,
            )


def _require_nonempty_str(value: Any, *, path: str) -> str:
    if value is None:
        raise ConfigError(
            f"missing required field '{path}'",
            code="ARTIFACT_MISSING_FIELD",
            path=path,
        )
    if not isinstance(value, str) or not value:
        raise ConfigError(
            f"{path} must be a non-empty string",
            code="ARTIFACT_TYPE_MISMATCH",
            path=path,
        )
    return value


def _validate_finite_float_tuple(values: Any, *, width: int, path: str) -> tuple[float, ...]:
    if isinstance(values, (str, bytes, Mapping)) or not isinstance(values, Sequence):
        raise ConfigError(
            f"{path} must be a sequence of numbers",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    if len(values) != width:
        raise ConfigError(
            f"{path} length {len(values)} != channel width {width}",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    result: list[float] = []
    for index, item in enumerate(values):
        if isinstance(item, bool) or not isinstance(item, (int, float)):
            raise ConfigError(
                f"{path}[{index}] must be a number",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path=f"{path}[{index}]",
            )
        numeric = float(item)
        if not math.isfinite(numeric):
            raise ConfigError(
                f"{path}[{index}] must be finite",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path=f"{path}[{index}]",
            )
        result.append(numeric)
    return tuple(result)


def _validate_unit_tuple(values: Any, *, width: int, path: str) -> tuple[str, ...]:
    if isinstance(values, (str, bytes, Mapping)) or not isinstance(values, Sequence):
        raise ConfigError(
            f"{path} must be a sequence of unit strings",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    if len(values) != width:
        raise ConfigError(
            f"{path} length {len(values)} != channel width {width}",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    result: list[str] = []
    for index, item in enumerate(values):
        if not isinstance(item, str) or item not in SUPPORTED_CONTROL_UNITS:
            raise ConfigError(
                f"{path}[{index}] has unsupported unit {item!r}",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path=f"{path}[{index}]",
            )
        result.append(item)
    return tuple(result)
