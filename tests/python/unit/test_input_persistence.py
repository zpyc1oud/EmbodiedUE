"""Paired input contract, policy container and saved Run behavior."""

import json
import struct
from dataclasses import replace
from pathlib import Path
from typing import Any, cast

import pytest

from tests.python.run_config_files import write_resolved_config
from uerl.application.run_config import load_run_config_source
from uerl.core.config.canonical import to_jsonable
from uerl.core.inputs import RayGroundFactory, StateInputFactory
from uerl.core.inputs.serialization import input_contract, parse_input_contract
from uerl.errors import ConfigError
from uerl.policy.artifact import PolicyArtifact
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.training import build_run_config

CORPUS = Path(__file__).parents[2] / "parity/cases/inputs/contract.json"


def _make_artifact() -> PolicyArtifact:
    return PolicyArtifact.read(CORPUS.parent.parent / "controller/cartpole_controller.uerlpol")


def _contract() -> dict[str, Any]:
    return cast(dict[str, Any], json.loads(CORPUS.read_text(encoding="utf-8")))


def test_literal_paired_contract_preserves_scalar_and_ray_meaning(tmp_path: Path) -> None:
    requirements = parse_input_contract(_contract())
    state, ray = requirements
    assert state.fields[0].shape == ()
    assert state.fields[0].width == 1
    assert StateInputFactory(state.fields).validate(state.spec) == state
    assert RayGroundFactory().validate(ray.spec) == ray
    assert input_contract(requirements) == _contract()
    artifact = replace(_make_artifact(), input_requirements=requirements)
    artifact.write(tmp_path / "input.uerlpol")
    restored = PolicyArtifact.read(tmp_path / "input.uerlpol")
    assert restored.format_version == 1
    assert restored.input_requirements == requirements
    assert restored.onnx == artifact.onnx


@pytest.mark.parametrize("case", json.loads(CORPUS.with_name("invalid_contracts.json").read_text()),
                         ids=lambda case: case["name"])
def test_persisted_contract_rejects_incomplete_or_changed_schema(case: dict[str, Any]) -> None:
    with pytest.raises(ConfigError):
        parse_input_contract(case["contract"])


def test_container_rejects_unknown_version_and_missing_input_contract(tmp_path: Path) -> None:
    artifact = _make_artifact()
    artifact.write(tmp_path / "v1.uerlpol")
    assert "input_contract" in artifact._json_payload()
    assert PolicyArtifact.read(tmp_path / "v1.uerlpol").input_requirements == ()
    # Non-v1 container versions are rejected outright.
    wrong_version = bytearray((tmp_path / "v1.uerlpol").read_bytes())
    struct.pack_into("<I", wrong_version, 8, 2)
    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.from_bytes(bytes(wrong_version))
    assert exc_info.value.code == "ARTIFACT_VERSION_MISMATCH"
    # Removing input_contract from the JSON payload is also rejected.
    raw = (tmp_path / "v1.uerlpol").read_bytes()
    json_len = struct.unpack_from("<I", raw, 12)[0]
    payload = json.loads(raw[16 : 16 + json_len].decode("utf-8"))
    payload.pop("input_contract")
    missing_json = json.dumps(payload).encode("utf-8")
    missing_contract = (
        struct.pack("<8sII", b"UERLPOL\x00", 1, len(missing_json))
        + missing_json
        + raw[16 + json_len :]
    )
    with pytest.raises(ConfigError, match="input_contract"):
        PolicyArtifact.from_bytes(missing_contract)


@pytest.mark.parametrize("legacy", [False, True])
def test_saved_run_restores_declarations_without_mutating_snapshot(tmp_path: Path, legacy: bool) -> None:
    specs = [row["spec"] for row in _contract()["requirements"]]
    config = build_run_config(CARTPOLE_TASK_ID, overrides={"worker.inputs": json.dumps(specs)})
    payload = to_jsonable(config)
    if legacy:
        del payload["worker"]["inputs"]
    path = write_resolved_config(tmp_path, payload)
    original = path.read_bytes()
    restored = load_run_config_source(None, tmp_path, strict=True).resolve({}).config
    assert restored.worker.inputs == (() if legacy else config.worker.inputs)
    assert path.read_bytes() == original
