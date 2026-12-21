from __future__ import annotations

import json
import stat
import sys
from pathlib import Path

from scripts.testing.run_cooked_smoke import CookedSmokeSpec, run_cooked_smoke, validate_evidence


def _make_fake_exe(tmp_path: Path, body: str) -> Path:
    script = tmp_path / "fake_uerl_host.py"
    script.write_text(f"#!{sys.executable}\n{body}\n", encoding="utf-8")
    script.chmod(script.stat().st_mode | stat.S_IXUSR)
    return script


def _valid_payload(*, model_id: str = "DA_PhantomX_FlatWalk", steps: int = 5) -> dict[str, object]:
    return {
        "model_id": model_id,
        "steps": [
            {
                "apply_ok": True,
                "policy_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                "actuator_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
            }
            for i in range(steps)
        ],
    }


def test_validate_evidence_passes_with_matching_golden(tmp_path: Path) -> None:
    golden = tmp_path / "golden.json"
    golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [0.5 * (i + 1), -0.4 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    spec = CookedSmokeSpec(
        executable=tmp_path / "unused",
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
        golden_path=golden,
    )
    result = validate_evidence(_valid_payload(), spec)
    assert result.ok, result.errors
    assert result.completed_steps == 5


def test_validate_evidence_rejects_zero_steps_wrong_model_and_swapped_columns(tmp_path: Path) -> None:
    spec = CookedSmokeSpec(
        executable=tmp_path / "unused",
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
    )

    zero_res = validate_evidence({"model_id": "DA_PhantomX_FlatWalk", "steps": []}, spec)
    assert not zero_res.ok

    wrong_model = validate_evidence(_valid_payload(model_id="OldModel"), spec)
    assert not wrong_model.ok

    bad_apply = _valid_payload()
    assert isinstance(bad_apply["steps"], list)
    bad_apply["steps"][2]["apply_ok"] = False
    assert not validate_evidence(bad_apply, spec).ok

    golden = tmp_path / "golden.json"
    golden.write_text(
        json.dumps(
            {
                "steps": [
                    {
                        "expected_action": [0.1 * (i + 1), -0.2 * (i + 1)],
                        "expected_targets": [-0.4 * (i + 1), 0.5 * (i + 1)],
                    }
                    for i in range(5)
                ]
            }
        ),
        encoding="utf-8",
    )
    swapped_spec = CookedSmokeSpec(
        executable=tmp_path / "unused",
        evidence_path=tmp_path / "evidence.json",
        expected_model_id="DA_PhantomX_FlatWalk",
        min_steps=5,
        expected_action_width=2,
        expected_target_width=2,
        golden_path=golden,
    )
    assert not validate_evidence(_valid_payload(), swapped_spec).ok


def test_run_cooked_smoke_end_to_end_and_failure_modes(tmp_path: Path) -> None:
    evidence = tmp_path / "smoke_out.json"
    missing_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=tmp_path / "does_not_exist",
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
        )
    )
    assert not missing_res.ok

    ok_exe = _make_fake_exe(
        tmp_path,
        """
import json, sys
from pathlib import Path
out = next(a.split("=", 1)[1] for a in sys.argv[1:] if a.startswith("-kinegen-smoke-out="))
Path(out).write_text(json.dumps({
    "model_id": "DA_PhantomX_FlatWalk",
    "steps": [{"apply_ok": True, "policy_action": [0.1, 0.2], "actuator_targets": [0.3, 0.4]} for _ in range(5)]
}), encoding="utf-8")
""",
    )
    ok_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=ok_exe,
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
            min_steps=5,
            expected_action_width=2,
            expected_target_width=2,
        )
    )
    assert ok_res.ok, ok_res.errors

    fail_exe = _make_fake_exe(tmp_path, "import sys; sys.stderr.write('NNE missing'); sys.exit(2)")
    fail_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=fail_exe,
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
        )
    )
    assert not fail_res.ok

    hang_exe = _make_fake_exe(tmp_path, "import time; time.sleep(5)")
    timeout_res = run_cooked_smoke(
        CookedSmokeSpec(
            executable=hang_exe,
            evidence_path=evidence,
            expected_model_id="DA_PhantomX_FlatWalk",
            timeout_s=0.2,
        )
    )
    assert not timeout_res.ok
