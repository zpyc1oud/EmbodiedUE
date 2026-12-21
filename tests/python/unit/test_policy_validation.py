from __future__ import annotations

import math
from types import MappingProxyType
from typing import Any

import pytest
from onnx import TensorProto, helper

from kinegen.errors import ConfigError
from kinegen.policy._validation import (
    SUPPORTED_CONTROL_UNITS,
    _feature_dim,
    _parse_onnx_model,
    _reject_unknown_keys,
    _require_mapping,
    _require_nonempty_str,
    _validate_finite_float_tuple,
    _validate_unit_tuple,
)


def _valid_onnx_bytes(*, in_dim: int = 4, out_dim: int = 2) -> bytes:
    x = helper.make_tensor_value_info("obs", TensorProto.FLOAT, ["batch", in_dim])
    y = helper.make_tensor_value_info("action", TensorProto.FLOAT, ["batch", out_dim])
    node = helper.make_node("Identity", inputs=["obs"], outputs=["action"])
    graph = helper.make_graph([node], "policy", [x], [y])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)])
    return bytes(model.SerializeToString())


def test_parse_onnx_model_accepts_valid_and_rejects_corrupt_or_invalid_graph() -> None:
    model = _parse_onnx_model(_valid_onnx_bytes(in_dim=3, out_dim=3))
    assert model.graph.name == "policy"

    with pytest.raises(ConfigError) as exc_info:
        _parse_onnx_model(b"not-a-valid-onnx-protobuf")
    assert exc_info.value.code == "ARTIFACT_ONNX_INVALID"
    assert exc_info.value.path == "onnx"

    bad_node = helper.make_node("Identity", inputs=["missing_tensor"], outputs=["action"])
    y = helper.make_tensor_value_info("action", TensorProto.FLOAT, [1, 2])
    bad_graph = helper.make_graph([bad_node], "broken", [], [y])
    bad_model = helper.make_model(bad_graph, opset_imports=[helper.make_opsetid("", 17)])
    with pytest.raises(ConfigError) as bad_exc:
        _parse_onnx_model(bad_model.SerializeToString())
    assert bad_exc.value.code == "ARTIFACT_ONNX_INVALID"
    assert bad_exc.value.path == "onnx"


def test_feature_dim_extracts_last_static_axis_and_rejects_invalid_shapes() -> None:
    valid_info = helper.make_tensor_value_info("frame", TensorProto.FLOAT, [1, 12])
    assert _feature_dim([valid_info], path="onnx.inputs") == 12

    with pytest.raises(ConfigError, match="no inputs") as empty_infos:
        _feature_dim([], path="onnx.inputs")
    assert empty_infos.value.code == "ARTIFACT_ONNX_INVALID"
    assert empty_infos.value.path == "onnx.inputs"

    int_info = helper.make_tensor_value_info("frame", TensorProto.INT32, [1, 12])
    with pytest.raises(ConfigError, match="float32") as int_exc:
        _feature_dim([int_info], path="onnx.outputs")
    assert int_exc.value.code == "ARTIFACT_ONNX_INVALID"

    scalar_info = helper.make_tensor_value_info("frame", TensorProto.FLOAT, [])
    with pytest.raises(ConfigError, match="rank 2") as empty_shape:
        _feature_dim([scalar_info], path="onnx.outputs")
    assert empty_shape.value.code == "ARTIFACT_ONNX_INVALID"
    assert empty_shape.value.path == "onnx.outputs"

    for bad_batch in (["batch", 12], [2, 12]):
        bad_info = helper.make_tensor_value_info("frame", TensorProto.FLOAT, bad_batch)
        with pytest.raises(ConfigError, match="batch dimension must be 1") as batch_exc:
            _feature_dim([bad_info], path="onnx.outputs")
        assert batch_exc.value.code == "ARTIFACT_ONNX_INVALID"

    dynamic_feature = helper.make_tensor_value_info("frame", TensorProto.FLOAT, [1, "dyn"])
    with pytest.raises(ConfigError, match="not a positive static value") as dyn_exc:
        _feature_dim([dynamic_feature], path="onnx.inputs")
    assert dyn_exc.value.code == "ARTIFACT_ONNX_INVALID"
    assert dyn_exc.value.path == "onnx.inputs"

    zero_feature = helper.make_tensor_value_info("frame", TensorProto.FLOAT, [1, 0])
    with pytest.raises(ConfigError, match="not a positive static value") as zero_exc:
        _feature_dim([zero_feature], path="onnx.outputs")
    assert zero_exc.value.code == "ARTIFACT_ONNX_INVALID"
    assert zero_exc.value.path == "onnx.outputs"


def test_require_mapping_validates_mapping_and_root_path() -> None:
    proxy = MappingProxyType({"a": 1})
    assert _require_mapping(proxy, path="manifest") is proxy

    with pytest.raises(ConfigError, match="manifest must be a mapping") as named_exc:
        _require_mapping(["not", "a", "mapping"], path="manifest")
    assert named_exc.value.code == "ARTIFACT_NOT_MAPPING"
    assert named_exc.value.path == "manifest"

    with pytest.raises(ConfigError, match="<root> must be a mapping") as root_exc:
        _require_mapping("bad", path="")
    assert root_exc.value.code == "ARTIFACT_NOT_MAPPING"
    assert root_exc.value.path is None


def test_reject_unknown_keys_passes_allowed_and_reports_exact_path() -> None:
    allowed = frozenset({"a", "b"})
    _reject_unknown_keys({"a": 1, "b": 2}, allowed, path="section")

    with pytest.raises(ConfigError, match="unknown artifact key 'extra'") as nested_exc:
        _reject_unknown_keys({"a": 1, "extra": 3}, allowed, path="section")
    assert nested_exc.value.code == "ARTIFACT_UNKNOWN_KEY"
    assert nested_exc.value.path == "section.extra"

    with pytest.raises(ConfigError, match="unknown artifact key 'extra'") as root_exc:
        _reject_unknown_keys({"extra": 3}, allowed, path="")
    assert root_exc.value.code == "ARTIFACT_UNKNOWN_KEY"
    assert root_exc.value.path == "extra"


def test_require_nonempty_str_handles_missing_empty_and_wrong_type() -> None:
    assert _require_nonempty_str("hello", path="manifest.name") == "hello"

    with pytest.raises(ConfigError, match="missing required field") as missing_exc:
        _require_nonempty_str(None, path="manifest.name")
    assert missing_exc.value.code == "ARTIFACT_MISSING_FIELD"
    assert missing_exc.value.path == "manifest.name"

    for bad in ("", 123, ["x"]):
        with pytest.raises(ConfigError, match="must be a non-empty string") as type_exc:
            _require_nonempty_str(bad, path="manifest.name")
        assert type_exc.value.code == "ARTIFACT_TYPE_MISMATCH"
        assert type_exc.value.path == "manifest.name"


def test_validate_finite_float_tuple_converts_and_rejects_bad_inputs() -> None:
    assert _validate_finite_float_tuple([1, -2.5, 0], width=3, path="ch.defaults") == (1.0, -2.5, 0.0)

    for non_seq in ("123", b"123", {"a": 1}, 42, None):
        with pytest.raises(ConfigError, match="must be a sequence of numbers") as exc_info:
            _validate_finite_float_tuple(non_seq, width=3, path="ch.defaults")
        assert exc_info.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
        assert exc_info.value.path == "ch.defaults"

    with pytest.raises(ConfigError, match="length 2 != channel width 3") as len_exc:
        _validate_finite_float_tuple([1.0, 2.0], width=3, path="ch.defaults")
    assert len_exc.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
    assert len_exc.value.path == "ch.defaults"

    bad_elements: list[Any] = [True, False, "1.0", None]
    for bad in bad_elements:
        with pytest.raises(ConfigError, match="must be a number") as num_exc:
            _validate_finite_float_tuple([0.0, bad], width=2, path="ch.defaults")
        assert num_exc.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
        assert num_exc.value.path == "ch.defaults[1]"

    for non_finite in (math.nan, math.inf, -math.inf):
        with pytest.raises(ConfigError, match="must be finite") as fin_exc:
            _validate_finite_float_tuple([0.0, non_finite], width=2, path="ch.defaults")
        assert fin_exc.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
        assert fin_exc.value.path == "ch.defaults[1]"


def test_validate_unit_tuple_accepts_supported_units_and_rejects_bad_inputs() -> None:
    all_units = sorted(SUPPORTED_CONTROL_UNITS)
    assert _validate_unit_tuple(all_units, width=len(all_units), path="ch.units") == tuple(all_units)

    for non_seq in ("m/s", b"m/s", {"u": "m/s"}, 1, None):
        with pytest.raises(ConfigError, match="must be a sequence of unit strings") as exc_info:
            _validate_unit_tuple(non_seq, width=1, path="ch.units")
        assert exc_info.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
        assert exc_info.value.path == "ch.units"

    with pytest.raises(ConfigError, match="length 1 != channel width 2") as len_exc:
        _validate_unit_tuple(["m/s"], width=2, path="ch.units")
    assert len_exc.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
    assert len_exc.value.path == "ch.units"

    for bad in ("deg/s", 123, None):
        with pytest.raises(ConfigError, match="has unsupported unit") as unit_exc:
            _validate_unit_tuple(["m/s", bad], width=2, path="ch.units")
        assert unit_exc.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"
        assert unit_exc.value.path == "ch.units[1]"
