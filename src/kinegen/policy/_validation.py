from __future__ import annotations

import math
from collections.abc import Mapping, Sequence
from typing import Any, Final

import onnx
from onnx import ModelProto, TensorProto

from kinegen.errors import ConfigError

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
    tensor_type = value_infos[0].type.tensor_type
    if tensor_type.elem_type != TensorProto.FLOAT:
        raise ConfigError(
            f"ONNX {path} must have float32 element type (got elem_type={tensor_type.elem_type})",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
    dims = list(tensor_type.shape.dim)
    if len(dims) != 2:
        raise ConfigError(
            f"ONNX {path} must have rank 2 [1, width], got rank {len(dims)}",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
    batch, feature = dims[0], dims[1]
    if batch.dim_value != 1:
        raise ConfigError(
            f"ONNX {path} batch dimension must be 1, got dim_value={batch.dim_value} dim_param={batch.dim_param!r}",
            code="ARTIFACT_ONNX_INVALID",
            path=path,
        )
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


def _require_sized_sequence(
    values: Any,
    *,
    width: int,
    path: str,
    item_desc: str,
) -> Sequence[Any]:
    if isinstance(values, (str, bytes, Mapping)) or not isinstance(values, Sequence):
        raise ConfigError(
            f"{path} must be a sequence of {item_desc}",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    if len(values) != width:
        raise ConfigError(
            f"{path} length {len(values)} != channel width {width}",
            code="ARTIFACT_CONTROL_INTERFACE_INVALID",
            path=path,
        )
    return values


def _validate_finite_float_tuple(values: Any, *, width: int, path: str) -> tuple[float, ...]:
    seq = _require_sized_sequence(values, width=width, path=path, item_desc="numbers")
    result: list[float] = []
    for index, item in enumerate(seq):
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
    seq = _require_sized_sequence(values, width=width, path=path, item_desc="unit strings")
    result: list[str] = []
    for index, item in enumerate(seq):
        if not isinstance(item, str) or item not in SUPPORTED_CONTROL_UNITS:
            raise ConfigError(
                f"{path}[{index}] has unsupported unit {item!r}",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path=f"{path}[{index}]",
            )
        result.append(item)
    return tuple(result)
