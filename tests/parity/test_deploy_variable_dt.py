from __future__ import annotations

import json
from pathlib import Path
from typing import cast

import numpy as np
import pytest
import torch

from kinegen.policy.artifact import PolicyArtifact
from kinegen.policy.reference import ReferencePolicyRunner
from tests.parity.helpers import flatten_command_targets as _flatten_command_targets

_CASE_ROOT = Path(__file__).resolve().parent / "cases" / "deploy_variable_dt"
_REPO = Path(__file__).resolve().parents[2]
_CASE = _CASE_ROOT / "phantomx_variable_dt.json"


def _load() -> tuple[dict[str, object], PolicyArtifact]:
    payload = json.loads(_CASE.read_text(encoding="utf-8"))
    artifact_path = Path(str(payload["artifact"]))
    if not artifact_path.is_absolute():
        artifact_path = (_REPO / artifact_path).resolve()
    return payload, PolicyArtifact.read(artifact_path)


def test_corpus_is_present() -> None:
    assert _CASE_ROOT.is_dir()
    assert _CASE.is_file()
    payload = json.loads(_CASE.read_text(encoding="utf-8"))
    assert len(payload.get("steps", [])) >= 5


def test_python_reference() -> None:

    payload, artifact = _load()
    tolerance = float(cast(float, payload["tolerance"]))
    required = {0.005, 0.010, 0.0173, 0.035}
    steps = payload["steps"]
    assert isinstance(steps, list)
    assert required.issubset({float(step["control_frame_dt"]) for step in steps})
    assert any(bool(step["history_reset"]) for step in steps)
    assert any("previous_action" in step for step in steps)

    runner = ReferencePolicyRunner(artifact)
    runner.reset()
    for index, step in enumerate(steps):
        assert isinstance(step, dict)
        result = runner.step(
            {name: torch.tensor([values], dtype=torch.float32) for name, values in step["raw_state"].items()},
            {name: torch.tensor([values], dtype=torch.float32) for name, values in step["commands"].items()},
            control_frame_dt=float(step["control_frame_dt"]),
            reset_history=bool(step["history_reset"]),
            previous_action=(
                torch.tensor([step["previous_action"]], dtype=torch.float32) if "previous_action" in step else None
            ),
        )
        for key in ("action",):
            actual = result[key].detach().cpu().reshape(-1).numpy()
            expected = np.asarray(step[f"expected_{key}"], dtype=np.float32)
            np.testing.assert_allclose(
                actual,
                expected,
                atol=tolerance,
                rtol=tolerance,
                err_msg=f"{_CASE.name} step {index} {key}",
            )
        targets = _flatten_command_targets(result, artifact.action_plan.command_fields)
        np.testing.assert_allclose(
            targets,
            np.asarray(step["expected_targets"], dtype=np.float32),
            atol=tolerance,
            rtol=tolerance,
            err_msg=f"step {index} targets",
        )


def test_does_not_quantize_dt() -> None:
    _payload, artifact = _load()
    step = json.loads(_CASE.read_text(encoding="utf-8"))["steps"][0]
    raw_state = {name: torch.tensor([values], dtype=torch.float32) for name, values in step["raw_state"].items()}
    commands = {name: torch.tensor([values], dtype=torch.float32) for name, values in step["commands"].items()}

    outputs: dict[float, np.ndarray] = {}
    for dt in (0.0173, 0.035):
        runner = ReferencePolicyRunner(artifact)
        result = runner.step(raw_state, commands, control_frame_dt=dt, reset_history=True)
        outputs[dt] = result["action"].detach().cpu().reshape(-1).numpy()

    diff = outputs[0.035] - outputs[0.0173]
    expected_diff = np.array([0.001 * (i + 1) * (0.035 - 0.0173) * 100.0 for i in range(18)], dtype=np.float32)
    np.testing.assert_allclose(diff, expected_diff, atol=2e-5, rtol=2e-5)


def test_variable_dt_generator_preserves_reviewed_historical_probe(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from tests.parity.cases.deploy_variable_dt import generate_fixture

    monkeypatch.setattr(generate_fixture, "OUT", tmp_path)
    monkeypatch.setattr(generate_fixture, "ARTIFACT_PATH", tmp_path / "probe.onnx")
    monkeypatch.setattr(generate_fixture, "CASE_PATH", tmp_path / "probe.json")
    monkeypatch.setattr(generate_fixture, "ROOT", tmp_path)
    with torch.random.fork_rng(devices=[]):
        generate_fixture.main()
    reviewed, artifact = _load()
    regenerated = PolicyArtifact.read(tmp_path / "probe.onnx")
    assert regenerated.observation_plan.to_json() == artifact.observation_plan.to_json()
    assert regenerated.action_plan.to_json() == artifact.action_plan.to_json()
    assert regenerated.timing.to_json() == artifact.timing.to_json()
    payload = json.loads((tmp_path / "probe.json").read_text(encoding="utf-8"))
    reviewed_steps = cast(list[dict[str, object]], reviewed["steps"])
    for index, (actual, expected) in enumerate(zip(payload["steps"], reviewed_steps, strict=True)):
        for field in ("expected_action", "expected_targets"):
            np.testing.assert_allclose(
                actual[field],
                cast(list[float], expected[field]),
                atol=2e-5,
                rtol=2e-5,
                err_msg=f"generated probe step {index} {field}",
            )
