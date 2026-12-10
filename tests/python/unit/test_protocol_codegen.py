"""Unit tests for protocol/bridge_protocol.json and scripts/generate_protocol.py."""

from __future__ import annotations

import json
import shutil
from pathlib import Path

import pytest

from scripts import generate_protocol
from uerl.core.codec import frames
from uerl.core.codec import json as codec_json


def test_generated_protocol_artifacts_are_up_to_date() -> None:
    """Checked-in Python and C++ generated protocol files must match the JSON schema."""

    stale = generate_protocol.run_codegen(
        generate_protocol.REPO_ROOT,
        generate_protocol.DEFAULT_SCHEMA_PATH,
        check=True,
    )
    assert stale == []


def test_python_runtime_constants_match_protocol_schema() -> None:
    """Python frames/json modules expose the exact values defined in bridge_protocol.json."""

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
    """Tampering with either generated file makes --check fail until regenerated (Red -> Green)."""

    schema_copy = tmp_path / "protocol" / "bridge_protocol.json"
    schema_copy.parent.mkdir(parents=True)
    shutil.copyfile(generate_protocol.DEFAULT_SCHEMA_PATH, schema_copy)

    # Generate clean copies into tmp_path
    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=False) == []
    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=True) == []

    # Mutate generated C++ header -> --check must detect drift
    cpp_path = tmp_path / generate_protocol.CPP_OUTPUT_REL
    cpp_path.write_text(cpp_path.read_text(encoding="utf-8").replace("0x0101", "0x9999"), encoding="utf-8")
    stale = generate_protocol.run_codegen(tmp_path, schema_copy, check=True)
    assert stale == [cpp_path]

    # Regenerate -> --check passes again
    generate_protocol.run_codegen(tmp_path, schema_copy, check=False)
    assert generate_protocol.run_codegen(tmp_path, schema_copy, check=True) == []


def test_load_protocol_schema_rejects_unsupported_version(tmp_path: Path) -> None:
    """Unknown schema versions fail explicitly instead of silently generating broken output."""

    bad_schema = tmp_path / "bad.json"
    bad_schema.write_text(json.dumps({"schema_version": 99}), encoding="utf-8")
    with pytest.raises(ValueError, match="Unsupported protocol schema_version"):
        generate_protocol.load_protocol_schema(bad_schema)
