from __future__ import annotations

import argparse
import json
import math
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

DEFAULT_QUICKSTART_MAP = "/UERLEngine/Maps/L_UERLQuickStart"


@dataclass(frozen=True)
class CookedSmokeSpec:
    executable: Path
    evidence_path: Path
    expected_model_id: str
    map_name: str = DEFAULT_QUICKSTART_MAP
    min_steps: int = 5
    expected_action_width: int = 18
    expected_target_width: int = 18
    timeout_s: float = 120.0
    golden_path: Path | None = None
    tolerance: float = 2.0e-5
    launch_args: tuple[str, ...] = ()
    extra_args: tuple[str, ...] = ()


@dataclass(frozen=True)
class CookedSmokeResult:
    live_smoke_ok: bool
    numeric_parity_ok: bool | None
    model_id: str
    map_name: str
    completed_steps: int
    errors: tuple[str, ...]

    @property
    def ok(self) -> bool:
        if not self.live_smoke_ok:
            return False
        return self.numeric_parity_ok is not False


def _check_finite_vector(value: Any, *, width: int, label: str, errors: list[str]) -> list[float] | None:
    if not isinstance(value, list) or len(value) != width:
        errors.append(f"{label}: expected list of length {width}")
        return None
    floats: list[float] = []
    for idx, item in enumerate(value):
        if not isinstance(item, (int, float)) or isinstance(item, bool) or not math.isfinite(float(item)):
            errors.append(f"{label}[{idx}]: non-finite value {item!r}")
            return None
        floats.append(float(item))
    return floats


def _compare_golden(
    steps: list[dict[str, Any]],
    golden_path: Path,
    *,
    tolerance: float,
    errors: list[str],
) -> bool:
    if not golden_path.is_file():
        errors.append(f"golden file missing: {golden_path}")
        return False
    golden_payload = json.loads(golden_path.read_text(encoding="utf-8"))
    golden_steps = golden_payload.get("steps")
    if not isinstance(golden_steps, list) or len(golden_steps) < len(steps):
        errors.append("golden file has fewer steps than recorded smoke evidence")
        return False

    for idx, (got, want) in enumerate(zip(steps, golden_steps, strict=False)):
        if "raw_state" in got and "raw_state" in want and isinstance(got["raw_state"], list):
            flat_want: list[float] = []
            want_raw = want["raw_state"]
            if isinstance(want_raw, dict):
                for vals in want_raw.values():
                    if isinstance(vals, list):
                        flat_want.extend(float(v) for v in vals)
            elif isinstance(want_raw, list):
                flat_want = [float(v) for v in want_raw]
            got_raw = [float(v) for v in got["raw_state"]]
            if len(got_raw) != len(flat_want):
                errors.append(f"step[{idx}].raw_state: width {len(got_raw)} != golden {len(flat_want)}")
                return False
            for col, (a, b) in enumerate(zip(got_raw, flat_want, strict=True)):
                if abs(a - b) > tolerance + tolerance * abs(b):
                    errors.append(f"step[{idx}].raw_state[{col}]: input mismatch |{a} - {b}|")
                    return False

        for got_key, want_key in (
            ("policy_action", "expected_action"),
            ("actuator_targets", "expected_targets"),
        ):
            got_vec = got.get(got_key)
            want_vec = want.get(want_key)
            if not isinstance(got_vec, list) or not isinstance(want_vec, list) or len(got_vec) != len(want_vec):
                errors.append(f"step[{idx}].{got_key}: width mismatch against golden")
                return False
            for col, (a, b) in enumerate(zip(got_vec, want_vec, strict=True)):
                diff = abs(float(a) - float(b))
                limit = tolerance + tolerance * abs(float(b))
                if diff > limit:
                    errors.append(f"step[{idx}].{got_key}[{col}]: |{a} - {b}| = {diff:.6g} > {limit:.6g}")
                    return False
    return True


def _map_matches(actual: str, expected: str) -> bool:
    if not expected:
        return True
    expected_leaf = expected.rsplit("/", 1)[-1]
    actual_leaf = actual.rsplit("/", 1)[-1]
    return actual == expected or actual_leaf == expected_leaf


def validate_evidence(payload: dict[str, Any], spec: CookedSmokeSpec) -> CookedSmokeResult:
    errors: list[str] = []
    model_id = str(payload.get("model_id", "")).strip()
    if not model_id:
        errors.append("evidence missing non-empty 'model_id'")
    elif model_id != spec.expected_model_id:
        errors.append(f"model_id mismatch: got {model_id!r}, expected {spec.expected_model_id!r}")

    actual_map = str(payload.get("map_name", "")).strip()
    if spec.map_name:
        if not actual_map:
            errors.append("evidence missing non-empty 'map_name'")
        elif not _map_matches(actual_map, spec.map_name):
            errors.append(f"map_name mismatch: got {actual_map!r}, expected {spec.map_name!r}")

    steps = payload.get("steps")
    if not isinstance(steps, list):
        errors.append("evidence missing 'steps' list")
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id=model_id,
            map_name=actual_map,
            completed_steps=0,
            errors=tuple(errors),
        )

    completed = len(steps)
    if completed == 0:
        errors.append("zero inference steps recorded in cooked smoke run")
    elif completed < spec.min_steps:
        errors.append(f"completed_steps {completed} < required min_steps {spec.min_steps}")

    valid_steps: list[dict[str, Any]] = []
    actions_seen: list[list[float]] = []
    targets_seen: list[list[float]] = []
    prev_step_index: int | None = None
    prev_elapsed: float | None = None

    for idx, step in enumerate(steps):
        if not isinstance(step, dict):
            errors.append(f"step[{idx}]: expected JSON object")
            continue
        if step.get("apply_ok") is not True:
            errors.append(f"step[{idx}]: actuator apply_ok is not true")

        step_index = step.get("step_index")
        if not isinstance(step_index, int) or isinstance(step_index, bool):
            errors.append(f"step[{idx}]: missing integer step_index")
        elif prev_step_index is not None and step_index <= prev_step_index:
            errors.append(f"step[{idx}]: non-increasing step_index {step_index} <= {prev_step_index}")
        else:
            prev_step_index = step_index

        elapsed = step.get("episode_elapsed_s")
        if not isinstance(elapsed, (int, float)) or isinstance(elapsed, bool) or not math.isfinite(float(elapsed)):
            errors.append(f"step[{idx}]: missing finite episode_elapsed_s")
        else:
            elapsed_f = float(elapsed)
            if prev_elapsed is not None and elapsed_f < prev_elapsed:
                errors.append(f"step[{idx}]: decreasing episode_elapsed_s {elapsed_f} < {prev_elapsed}")
            prev_elapsed = elapsed_f

        action_vec = _check_finite_vector(
            step.get("policy_action"),
            width=spec.expected_action_width,
            label=f"step[{idx}].policy_action",
            errors=errors,
        )
        target_vec = _check_finite_vector(
            step.get("actuator_targets"),
            width=spec.expected_target_width,
            label=f"step[{idx}].actuator_targets",
            errors=errors,
        )
        if action_vec is not None:
            actions_seen.append(action_vec)
        if target_vec is not None:
            targets_seen.append(target_vec)
        valid_steps.append(step)

    if len(actions_seen) >= 2 and all(all(v == 0.0 for v in vec) for vec in actions_seen):
        errors.append("degenerate smoke evidence: all policy_action vectors are identically zero")
    if len(targets_seen) >= 2 and all(all(v == 0.0 for v in vec) for vec in targets_seen):
        errors.append("degenerate smoke evidence: all actuator_targets vectors are identically zero")

    live_smoke_ok = len(errors) == 0
    numeric_parity_ok: bool | None = None
    if spec.golden_path is not None and live_smoke_ok:
        numeric_parity_ok = _compare_golden(valid_steps, spec.golden_path, tolerance=spec.tolerance, errors=errors)

    return CookedSmokeResult(
        live_smoke_ok=live_smoke_ok,
        numeric_parity_ok=numeric_parity_ok,
        model_id=model_id,
        map_name=actual_map,
        completed_steps=completed,
        errors=tuple(errors),
    )


def run_cooked_smoke(spec: CookedSmokeSpec) -> CookedSmokeResult:
    if not spec.executable.is_file():
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=(f"staged executable not found: {spec.executable}",),
        )

    if spec.evidence_path.exists():
        spec.evidence_path.unlink()
    spec.evidence_path.parent.mkdir(parents=True, exist_ok=True)

    cmd = [
        str(spec.executable),
        *spec.launch_args,
        *([] if not spec.map_name else [spec.map_name]),
        "-nullrhi",
        "-unattended",
        "-nosound",
        "-NoSplash",
        f"-kinegen-smoke-out={spec.evidence_path}",
        f"-kinegen-smoke-steps={spec.min_steps}",
        *spec.extra_args,
    ]
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=spec.timeout_s,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=(f"cooked smoke timed out after {spec.timeout_s}s",),
        )

    if proc.returncode != 0:
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=(f"cooked smoke exited with code {proc.returncode}: {proc.stderr.strip()}",),
        )

    if not spec.evidence_path.is_file():
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=(f"cooked smoke produced no evidence file at {spec.evidence_path}",),
        )

    try:
        payload = json.loads(spec.evidence_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=(f"invalid JSON evidence: {exc}",),
        )

    if not isinstance(payload, dict):
        return CookedSmokeResult(
            live_smoke_ok=False,
            numeric_parity_ok=None,
            model_id="",
            map_name="",
            completed_steps=0,
            errors=("evidence root must be a JSON object",),
        )
    return validate_evidence(payload, spec)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run and verify a staged Win64 cooked policy smoke test.")
    parser.add_argument("--exe", type=Path, required=True, help="Path to staged UERLHost.exe")
    parser.add_argument("--evidence", type=Path, required=True, help="Output JSON path for smoke step evidence")
    parser.add_argument("--expected-model-id", required=True, help="Expected model asset name")
    parser.add_argument("--map", dest="map_name", default=DEFAULT_QUICKSTART_MAP, help="Cooked map to launch")
    parser.add_argument("--min-steps", type=int, default=5)
    parser.add_argument("--action-width", type=int, default=18)
    parser.add_argument("--target-width", type=int, default=18)
    parser.add_argument("--timeout", type=float, default=120.0)
    parser.add_argument("--golden", type=Path, default=None)
    parser.add_argument("--tolerance", type=float, default=2.0e-5)
    args, extra = parser.parse_known_args(argv)

    result = run_cooked_smoke(
        CookedSmokeSpec(
            executable=args.exe,
            evidence_path=args.evidence,
            expected_model_id=args.expected_model_id,
            map_name=args.map_name,
            min_steps=args.min_steps,
            expected_action_width=args.action_width,
            expected_target_width=args.target_width,
            timeout_s=args.timeout,
            golden_path=args.golden,
            tolerance=args.tolerance,
            extra_args=tuple(extra),
        )
    )
    parity_label = "SKIPPED" if result.numeric_parity_ok is None else ("PASS" if result.numeric_parity_ok else "FAIL")
    live_label = "PASS" if result.live_smoke_ok else "FAIL"
    if not result.ok:
        for err in result.errors:
            print(f"[cooked-smoke FAIL] {err}", file=sys.stderr)
        print(f"[cooked-smoke] live_smoke={live_label} numeric_parity={parity_label}", file=sys.stderr)
        return 1
    print(
        f"[cooked-smoke] live_smoke={live_label} numeric_parity={parity_label} "
        f"model={result.model_id} map={result.map_name} steps={result.completed_steps}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
