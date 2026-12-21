import json
from dataclasses import replace
from pathlib import Path
from typing import Any, cast

import onnx
import pytest

from kinegen.application.run_config import load_run_config_source
from kinegen.core.config.canonical import to_jsonable
from kinegen.core.inputs import RayGroundFactory, StateInputFactory
from kinegen.core.inputs.serialization import input_contract, parse_input_contract
from kinegen.errors import ConfigError
from kinegen.policy.artifact import PolicyArtifact
from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
from kinegen.training import build_run_config
from tests.python.run_config_files import write_resolved_config

CORPUS = Path(__file__).parents[2] / "parity/cases/inputs/contract.json"


def _make_artifact() -> PolicyArtifact:
    return PolicyArtifact.read(CORPUS.parent.parent / "controller/cartpole_controller.onnx")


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
    artifact.write(tmp_path / "input.onnx")
    restored = PolicyArtifact.read(tmp_path / "input.onnx")
    assert restored.frame_layout and restored.output_layout
    assert restored.input_requirements == requirements
    assert restored.onnx == (tmp_path / "input.onnx").read_bytes()


@pytest.mark.parametrize(
    "case", json.loads(CORPUS.with_name("invalid_contracts.json").read_text()), ids=lambda case: case["name"]
)
def test_persisted_contract_rejects_incomplete_or_changed_schema(case: dict[str, Any]) -> None:
    with pytest.raises(ConfigError):
        parse_input_contract(case["contract"])


def test_container_rejects_unknown_version_and_missing_input_contract(tmp_path: Path) -> None:
    artifact = _make_artifact()
    artifact.write(tmp_path / "v2.onnx")
    assert "input_contract" in artifact._json_payload()
    assert PolicyArtifact.read(tmp_path / "v2.onnx").input_requirements == ()
    model = onnx.load(tmp_path / "v2.onnx")
    payload = json.loads(model.metadata_props[0].value)
    model.metadata_props[0].value = json.dumps(dict(payload, unexpected_key=1))
    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.from_bytes(model.SerializeToString())
    assert exc_info.value.code == "ARTIFACT_UNKNOWN_KEY"
    payload.pop("input_contract")
    model.metadata_props[0].value = json.dumps(payload)
    with pytest.raises(ConfigError, match="input_contract"):
        PolicyArtifact.from_bytes(model.SerializeToString())


def test_saved_run_restores_declarations_without_mutating_snapshot(tmp_path: Path) -> None:
    specs = [row["spec"] for row in _contract()["requirements"]]
    config = build_run_config(CARTPOLE_TASK_ID, overrides={"worker.inputs": json.dumps(specs)})
    payload = to_jsonable(config)
    path = write_resolved_config(tmp_path, payload)
    original = path.read_bytes()
    restored = load_run_config_source(None, tmp_path, strict=True).resolve({}).config
    assert restored.worker.inputs == config.worker.inputs
    assert path.read_bytes() == original


def test_saved_run_rejects_snapshot_missing_inputs(tmp_path: Path) -> None:
    payload = to_jsonable(build_run_config(CARTPOLE_TASK_ID))
    del payload["worker"]["inputs"]
    write_resolved_config(tmp_path, payload)
    with pytest.raises(ConfigError, match="inputs"):
        load_run_config_source(None, tmp_path, strict=True).resolve({})
