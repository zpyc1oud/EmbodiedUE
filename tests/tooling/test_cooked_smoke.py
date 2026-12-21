from __future__ import annotations

import json
import sys
from pathlib import Path

from scripts.testing.run_cooked_smoke import (
    DEFAULT_QUICKSTART_MAP,
    CookedSmokeSpec,
    run_cooked_smoke,
    validate_evidence,
)


def _make_fake_script(tmp_path: Path, name: str, body: str) -> Path:
    script = tmp_path / name
    script.write_text(f"{body}\n", encoding="utf-8")
    return script


def _valid_payload(
    *,
    model_id: str = "DA_PhantomX_FlatWalk",
    map_name: str = "L_UERLQuickStart",
    steps: int = 5,
) -> dict[str, object]:
    return {
        "model_id": model_id,
        "map_name": map_name,
        "steps": [
            {
                "step_index": i,
                "episode_elapsed_s": 0.005 * i,
                "apply_ok": True,
                "raw_state": [0.01 * (i + 1), -0.02 * (i + 1)],
                "policy_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                "actuator_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
            }
            for i in range(steps)
        ],
    }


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


def test_validate_evidence_rejects_degenerate_wrong_map_and_input_or_column_mismatch(tmp_path: Path) -> None:
    spec = CookedSmokeSpec(
        executable=Path(sys.executable),
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        map_name=DEFAULT_QUICKSTART_MAP,
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
    )

    assert not validate_evidence(
        {"model_id": "DA_PhantomX_FlatWalk", "map_name": "L_UERLQuickStart", "steps": []}, spec
    ).ok
    assert not validate_evidence(_valid_payload(model_id="OldModel"), spec).ok
    assert not validate_evidence(_valid_payload(map_name="Entry"), spec).ok

    all_zero = {
        "model_id": "DA_PhantomX_FlatWalk",
        "map_name": "L_UERLQuickStart",
        "steps": [
            {
                "step_index": i,
                "episode_elapsed_s": 0.005 * i,
                "apply_ok": True,
                "policy_action": [0.0, 0.0],
                "actuator_targets": [0.0, 0.0],
            }
            for i in range(5)
        ],
    }
    assert not validate_evidence(all_zero, spec).live_smoke_ok

    bad_input_golden = tmp_path / "bad_input_golden.json"
    bad_input_golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "raw_state": [9.9, 9.9],
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    input_mismatch = validate_evidence(
        _valid_payload(),
        CookedSmokeSpec(
            executable=Path(sys.executable),
            evidence_path=tmp_path / "evidence.json",
            expected_model_id="DA_PhantomX_FlatWalk",
            map_name=DEFAULT_QUICKSTART_MAP,
            min_steps=5,
            expected_action_width=2,
            expected_target_width=2,
            golden_path=bad_input_golden,
        ),
    )
    assert input_mismatch.live_smoke_ok
    assert input_mismatch.numeric_parity_ok is False
    assert not input_mismatch.ok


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
