from __future__ import annotations

import json
import shutil
from pathlib import Path

import pytest

from kinegen.core.codec import frames
from kinegen.core.codec import json as codec_json
from scripts.checks import generate_protocol


def test_python_runtime_constants_match_protocol_schema() -> None:

    schema = generate_protocol.load_protocol_schema(generate_protocol.DEFAULT_SCHEMA_PATH)
    wire = schema["wire"]
    assert frames.MAGIC == int(wire["magic"], 16)
    assert frames.PROTOCOL == (wire["protocol_major"], wire["protocol_minor"])
    assert frames.HEADER_SIZE == wire["frame_header_size"]
    assert frames.MAX_CONTROL_PAYLOAD_BYTES == wire["max_control_payload_bytes"]
    assert codec_json.MAX_CONTROL_PAYLOAD_BYTES == wire["max_control_payload_bytes"]
    assert frames.MAX_DATA_PAYLOAD_BYTES == wire["max_data_payload_bytes"]
    for msg in schema["messages"]:
        assert getattr(frames, msg["py_name"]) == int(msg["code"], 16)
    for flag in schema["flags"]:
        assert getattr(frames, flag["py_name"]) == int(flag["mask"], 16)
    for err in schema["bridge_error_codes"]:
        assert getattr(frames.BridgeErrorCode, err["py_name"]) == err["code"]


def test_check_mode_fails_loudly_on_drift_and_passes_after_regeneration(tmp_path: Path) -> None:

    schema_copy = tmp_path / "protocol" / "bridge_protocol.json"
    schema_copy.parent.mkdir(parents=True)
    shutil.copyfile(generate_protocol.DEFAULT_SCHEMA_PATH, schema_copy)

    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=False) == []
    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=True) == []

    cpp_path = tmp_path / generate_protocol.CPP_OUTPUT_REL
    cpp_path.write_text(cpp_path.read_text(encoding="utf-8").replace("0x0101", "0x9999"), encoding="utf-8")
    stale = generate_protocol.run_codegen(tmp_path, schema_copy, check=True)
    assert stale == [cpp_path]

    generate_protocol.run_codegen(tmp_path, schema_copy, check=False)
    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=True) == []


def test_load_protocol_schema_rejects_unsupported_version(tmp_path: Path) -> None:

    bad_schema = tmp_path / "bad.json"
    bad_schema.write_text(json.dumps({"schema_version": 99}), encoding="utf-8")
    with pytest.raises(ValueError, match="Unsupported protocol schema_version"):
        generate_protocol.load_protocol_schema(bad_schema)
