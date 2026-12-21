from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import Any

from kinegen.policy.artifact import PolicyArtifact
from scripts.testing.run_cooked_smoke import (
    DEFAULT_QUICKSTART_MAP,
    CookedSmokeSpec,
    run_cooked_smoke,
    validate_evidence,
)

_REPO = Path(__file__).resolve().parents[2]
_SMOOTH_GOLDEN = _REPO / "tests/parity/fixtures/deploy_baseline/phantomx_continuous_smooth.json"


def _make_fake_script(tmp_path: Path, name: str, body: str) -> Path:
    script = tmp_path / name
    script.write_text(f"{body}\n", encoding="utf-8")
    return script


def _valid_payload(
    *,
    model_id: str = "DA_PhantomX_FlatWalk",
    map_name: str = "L_UERLQuickStart",
    cooked_build: bool | None = True,
    steps: int = 5,
    include_raw_state: bool = True,
) -> dict[str, Any]:
    step_list: list[dict[str, Any]] = []
    for i in range(steps):
        entry: dict[str, Any] = {
            "step_index": i,
            "episode_elapsed_s": 0.005 * i,
            "apply_ok": True,
            "policy_action": [0.1 * (i + 1), -0.2 * (i + 1)],
            "actuator_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
        }
        if include_raw_state:
            entry["raw_state"] = [0.01 * (i + 1), -0.02 * (i + 1)]
        step_list.append(entry)
    payload: dict[str, Any] = {
        "model_id": model_id,
        "map_name": map_name,
        "steps": step_list,
    }
    if cooked_build is not None:
        payload["cooked_build"] = cooked_build
    return payload


def test_validate_evidence_separates_live_smoke_and_numeric_parity(tmp_path: Path) -> None:
    base_spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
    )
    live_only = validate_evidence(_valid_payload(), base_spec)
    assert live_only.live_smoke_ok, live_only.errors
    assert live_only.numeric_parity_ok is None
    assert live_only.ok

    golden = tmp_path / "golden.json"
    golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "raw_state": [0.01 * (i + 1), -0.02 * (i + 1)],
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    with_golden = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
        golden_path=golden,
    )
    paired = validate_evidence(_valid_payload(), with_golden)
    assert paired.live_smoke_ok
    assert paired.numeric_parity_ok is True
    assert paired.ok


def test_validate_evidence_rejects_uncooked_degenerate_wrong_map_and_missing_or_bad_inputs(tmp_path: Path) -> None:
    spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
    )

    assert not validate_evidence(_valid_payload(cooked_build=False), spec).live_smoke_ok
    assert not validate_evidence(_valid_payload(cooked_build=None), spec).live_smoke_ok
    assert not validate_evidence(
        {"cooked_build": True, "model_id": "DA_PhantomX_FlatWalk", "map_name": "L_UERLQuickStart", "steps": []}, spec
    ).ok
    assert not validate_evidence(_valid_payload(model_id="OldModel"), spec).ok
    assert not validate_evidence(_valid_payload(map_name="Entry"), spec).ok

    all_zero = _valid_payload()
    for step in all_zero["steps"]:
        step["policy_action"] = [0.0, 0.0]
        step["actuator_targets"] = [0.0, 0.0]
    assert not validate_evidence(all_zero, spec).live_smoke_ok

    golden = tmp_path / "golden.json"
    golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "raw_state": [0.01 * (i + 1), -0.02 * (i + 1)],
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    golden_spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
        golden_path=golden,
    )
    missing_raw = validate_evidence(_valid_payload(include_raw_state=False), golden_spec)
    assert missing_raw.live_smoke_ok
    assert missing_raw.numeric_parity_ok is False
    assert not missing_raw.ok

    bad_raw = _valid_payload()
    bad_raw["steps"][0]["raw_state"] = [9.9, 9.9]
    mismatch = validate_evidence(bad_raw, golden_spec)
    assert mismatch.live_smoke_ok
    assert mismatch.numeric_parity_ok is False
    assert not mismatch.ok

    untyped_dict_golden = tmp_path / "untyped_dict_golden.json"
    untyped_dict_golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "raw_state": {"a": [0.01 * (i + 1)], "b": [-0.02 * (i + 1)]},
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    untyped_spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
        golden_path=untyped_dict_golden,
    )
    no_layout = validate_evidence(_valid_payload(), untyped_spec)
    assert no_layout.live_smoke_ok
    assert no_layout.numeric_parity_ok is False
    assert not no_layout.ok


def test_smooth_golden_aligns_flat_raw_state_regardless_of_json_key_order(tmp_path: Path) -> None:
    golden_payload = json.loads(_SMOOTH_GOLDEN.read_text(encoding="utf-8"))
    artifact = PolicyArtifact.read(_REPO / golden_payload["artifact"])
    state_order = list(artifact.observation_plan.state_requirements)

    shuffled_steps = []
    for step in golden_payload["steps"]:
        reversed_raw = dict(reversed(list(step["raw_state"].items())))
        shuffled_steps.append({**step, "raw_state": reversed_raw})
    shuffled_golden = tmp_path / "smooth_shuffled.json"
    shuffled_golden.write_text(
        json.dumps({**golden_payload, "steps": shuffled_steps}),
        encoding="utf-8",
    )

    packed_steps = []
    for idx, step in enumerate(golden_payload["steps"]):
        flat_raw: list[float] = []
        for field in state_order:
            flat_raw.extend(float(v) for v in step["raw_state"][field])
        packed_steps.append(
            {
                "step_index": idx,
                "episode_elapsed_s": 0.005 * idx,
                "apply_ok": True,
                "raw_state": flat_raw,
                "policy_action": step["expected_action"],
                "actuator_targets": step["expected_targets"],
            }
        )

    evidence = {
        "cooked_build": True,
        "model_id": "PhantomXContinuousSmooth",
        "map_name": "L_UERLQuickStart",
        "raw_state_fields": [
            {"name": field, "width": len(golden_payload["steps"][0]["raw_state"][field])} for field in state_order
        ],
        "steps": packed_steps,
    }
    spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="PhantomXContinuousSmooth",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=len(packed_steps),
        expected_action_width=18,
        expected_target_width=18,
        golden_path=shuffled_golden,
    )
    res = validate_evidence(evidence, spec)
    assert res.live_smoke_ok, res.errors
    assert res.numeric_parity_ok is True, res.errors
    assert res.ok

    evidence_no_raw = {
        **evidence,
        "steps": [{k: v for k, v in s.items() if k != "raw_state"} for s in packed_steps],
    }
    res_missing = validate_evidence(evidence_no_raw, spec)
    assert res_missing.live_smoke_ok
    assert res_missing.numeric_parity_ok is False
    assert not res_missing.ok


def test_run_cooked_smoke_uses_cross_platform_launch_and_handles_failures(tmp_path: Path) -> None:
    evidence = tmp_path / "smoke_out.json"
    missing_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=tmp_path / "does_not_exist",
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
        )
    )
    assert not missing_res.ok

    ok_script = _make_fake_script(
        tmp_path,
        "fake_ok.py",
        """
import json, sys
from pathlib import Path
map_arg = sys.argv[1]
out = next(a.split("=", 1)[1] for a in sys.argv[1:] if a.startswith("-kinegen-smoke-out="))
Path(out).write_text(json.dumps({
    "cooked_build": True,
    "model_id": "DA_PhantomX_FlatWalk",
    "map_name": map_arg,
    "steps": [
        {
            "step_index": i,
            "episode_elapsed_s": 0.005 * i,
            "apply_ok": True,
            "policy_action": [0.1 * (i + 1), 0.2 * (i + 1)],
            "actuator_targets": [0.3 * (i + 1), 0.4 * (i + 1)],
        }
        for i in range(5)
    ],
}), encoding="utf-8")
""",
    )
    ok_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=Path(sys.executable),
            launch_args=(str(ok_script),),
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
            map_name=DEFAULT_QUICKSTART_MAP,
            min_steps=5,
            expected_action_width=2,
            expected_target_width=2,
        )
    )
    assert ok_res.live_smoke_ok, ok_res.errors
    assert ok_res.numeric_parity_ok is None

    fail_script = _make_fake_script(
        tmp_path, "fake_fail.py", "import sys; sys.stderr.write('NNE missing'); sys.exit(2)"
    )
    assert not run_cooked_smoke(
        CookedSmokeSpec(
            executable=Path(sys.executable),
            launch_args=(str(fail_script),),
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
        )
    ).ok

    hang_script = _make_fake_script(tmp_path, "fake_hang.py", "import time; time.sleep(5)")
    assert not run_cooked_smoke(
        CookedSmokeSpec(
            executable=Path(sys.executable),
            launch_args=(str(hang_script),),
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
            timeout_s=0.2,
        )
    ).ok
