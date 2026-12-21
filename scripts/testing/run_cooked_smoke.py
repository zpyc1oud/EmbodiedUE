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
_REPO_ROOT = Path(__file__).resolve().parents[2]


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


def _fail(message: str) -> CookedSmokeResult:
    return CookedSmokeResult(
        live_smoke_ok=False,
        numeric_parity_ok=None,
        model_id="",
        map_name="",
        completed_steps=0,
        errors=(message,),
    )


def _check_finite_vector(
    value: Any,
    *,
    width: int | None,
    label: str,
    errors: list[str],
) -> list[float] | None:
    if not isinstance(value, list):
        errors.append(f"{label}: expected JSON array")
        return None
    if width is not None and len(value) != width:
        errors.append(f"{label}: expected length {width}, got {len(value)}")
        return None
    floats: list[float] = []
    for idx, item in enumerate(value):
        if not isinstance(item, (int, float)) or isinstance(item, bool) or not math.isfinite(float(item)):
            errors.append(f"{label}[{idx}]: non-finite value {item!r}")
            return None
        floats.append(float(item))
    return floats


def _vectors_close(
    got_vec: list[float],
    want_vec: list[float],
    *,
    tolerance: float,
    label: str,
    errors: list[str],
) -> bool:
    if len(got_vec) != len(want_vec):
        errors.append(f"{label}: width {len(got_vec)} != golden {len(want_vec)}")
        return False
    for col, (a, b) in enumerate(zip(got_vec, want_vec, strict=True)):
        diff = abs(a - b)
        limit = tolerance + tolerance * abs(b)
        if diff > limit:
            errors.append(f"{label}[{col}]: |{a} - {b}| = {diff:.6g} > {limit:.6g}")
            return False
    return True


def _parse_field_layout(raw: Any, *, label: str, errors: list[str]) -> list[tuple[str, int]] | None:
    if raw is None:
        return None
    if not isinstance(raw, list) or not raw:
        errors.append(f"{label}: expected non-empty list of {{name, width}} descriptors")
        return None
    layout: list[tuple[str, int]] = []
    seen: set[str] = set()
    for idx, entry in enumerate(raw):
        if not isinstance(entry, dict):
            errors.append(f"{label}[{idx}]: expected object")
            return None
        name = entry.get("name")
        width = entry.get("width")
        if not isinstance(name, str) or not name.strip():
            errors.append(f"{label}[{idx}]: missing non-empty name")
            return None
        if not isinstance(width, int) or isinstance(width, bool) or width <= 0:
            errors.append(f"{label}[{idx}]: width must be positive int")
            return None
        if name in seen:
            errors.append(f"{label}[{idx}]: duplicate field {name!r}")
            return None
        seen.add(name)
        layout.append((name, width))
    return layout


def _layout_from_golden_artifact(golden_payload: dict[str, Any]) -> list[tuple[str, int]] | None:
    artifact_rel = golden_payload.get("artifact")
    if not isinstance(artifact_rel, str) or not artifact_rel.strip():
        return None
    artifact_path = Path(artifact_rel)
    if not artifact_path.is_absolute():
        artifact_path = _REPO_ROOT / artifact_path
    if not artifact_path.is_file():
        return None
    from kinegen.policy.artifact import PolicyArtifact

    artifact = PolicyArtifact.read(artifact_path)
    widths: dict[str, int] = {}
    for op in artifact.observation_plan.ops:
        if op.op == "select":
            widths[str(op.params["field"])] = int(op.width)
    layout = [(field, widths[field]) for field in artifact.observation_plan.state_requirements if field in widths]
    return layout or None


def _unpack_named_raw_state(
    raw: Any,
    layout: list[tuple[str, int]] | None,
    *,
    label: str,
    errors: list[str],
) -> dict[str, list[float]] | None:
    if isinstance(raw, dict):
        if not raw:
            errors.append(f"{label}: empty raw_state dict")
            return None
        parsed: dict[str, list[float]] = {}
        for name, values in raw.items():
            vec = _check_finite_vector(values, width=None, label=f"{label}.{name}", errors=errors)
            if vec is None:
                return None
            parsed[str(name)] = vec
        return parsed

    if isinstance(raw, list):
        if layout is None:
            errors.append(f"{label}: flat raw_state requires explicit raw_state_fields layout")
            return None
        expected_total = sum(width for _, width in layout)
        flat = _check_finite_vector(raw, width=expected_total, label=label, errors=errors)
        if flat is None:
            return None
        unpacked: dict[str, list[float]] = {}
        offset = 0
        for name, width in layout:
            unpacked[name] = flat[offset : offset + width]
            offset += width
        return unpacked

    errors.append(f"{label}: missing or invalid raw_state")
    return None


def _compare_raw_state_step(
    got_raw: Any,
    want_raw: Any,
    *,
    got_layout: list[tuple[str, int]] | None,
    want_layout: list[tuple[str, int]] | None,
    step_idx: int,
    tolerance: float,
    errors: list[str],
) -> bool:
    if got_raw is None:
        errors.append(f"step[{step_idx}].raw_state: missing in smoke evidence")
        return False
    if want_raw is None:
        errors.append(f"step[{step_idx}].raw_state: missing in golden")
        return False

    if isinstance(got_raw, list) and isinstance(want_raw, list) and got_layout is None and want_layout is None:
        want_vec = _check_finite_vector(want_raw, width=None, label=f"golden.step[{step_idx}].raw_state", errors=errors)
        if want_vec is None:
            return False
        got_vec = _check_finite_vector(got_raw, width=len(want_vec), label=f"step[{step_idx}].raw_state", errors=errors)
        if got_vec is None:
            return False
        return _vectors_close(
            got_vec, want_vec, tolerance=tolerance, label=f"step[{step_idx}].raw_state", errors=errors
        )

    effective_got_layout = got_layout if got_layout is not None else want_layout
    effective_want_layout = want_layout if want_layout is not None else got_layout
    got_map = _unpack_named_raw_state(got_raw, effective_got_layout, label=f"step[{step_idx}].raw_state", errors=errors)
    want_map = _unpack_named_raw_state(
        want_raw, effective_want_layout, label=f"golden.step[{step_idx}].raw_state", errors=errors
    )
    if got_map is None or want_map is None:
        return False

    if set(got_map.keys()) != set(want_map.keys()):
        missing = sorted(set(want_map.keys()) - set(got_map.keys()))
        extra = sorted(set(got_map.keys()) - set(want_map.keys()))
        errors.append(f"step[{step_idx}].raw_state: field mismatch missing={missing} extra={extra}")
        return False

    for name in sorted(want_map.keys()):
        got_vec = got_map[name]
        want_vec = want_map[name]
        if not _vectors_close(
            got_vec, want_vec, tolerance=tolerance, label=f"step[{step_idx}].raw_state.{name}", errors=errors
        ):
            return False
    return True


def _compare_golden(
    payload: dict[str, Any],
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

    err_before = len(errors)
    got_layout = _parse_field_layout(payload.get("raw_state_fields"), label="evidence.raw_state_fields", errors=errors)
    want_layout = _parse_field_layout(
        golden_payload.get("raw_state_fields"), label="golden.raw_state_fields", errors=errors
    )
    if len(errors) > err_before:
        return False
    if want_layout is None:
        want_layout = _layout_from_golden_artifact(golden_payload)

    for idx, (got, want) in enumerate(zip(steps, golden_steps, strict=False)):
        if not _compare_raw_state_step(
            got.get("raw_state"),
            want.get("raw_state"),
            got_layout=got_layout,
            want_layout=want_layout,
            step_idx=idx,
            tolerance=tolerance,
            errors=errors,
        ):
            return False

        for got_key, want_key in (
            ("policy_action", "expected_action"),
            ("actuator_targets", "expected_targets"),
        ):
            want_vec = _check_finite_vector(
                want.get(want_key), width=None, label=f"golden.step[{idx}].{want_key}", errors=errors
            )
            if want_vec is None:
                return False
            got_vec = _check_finite_vector(
                got.get(got_key), width=len(want_vec), label=f"step[{idx}].{got_key}", errors=errors
            )
            if got_vec is None:
                return False
            if not _vectors_close(
                got_vec, want_vec, tolerance=tolerance, label=f"step[{idx}].{got_key}", errors=errors
            ):
                return False
    return True


def _map_matches(actual: str, expected: str) -> bool:
    if not expected:
        return True
    return actual == expected or actual.rsplit("/", 1)[-1] == expected.rsplit("/", 1)[-1]


def validate_evidence(payload: dict[str, Any], spec: CookedSmokeSpec) -> CookedSmokeResult:
    errors: list[str] = []
    if payload.get("cooked_build") is not True:
        errors.append(f"cooked_build must be true, got {payload.get('cooked_build')!r}")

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
        numeric_parity_ok = _compare_golden(
            payload, valid_steps, spec.golden_path, tolerance=spec.tolerance, errors=errors
        )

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
        return _fail(f"staged executable not found: {spec.executable}")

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
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=spec.timeout_s, check=False)
    except subprocess.TimeoutExpired:
        return _fail(f"cooked smoke timed out after {spec.timeout_s}s")

    if proc.returncode != 0:
        return _fail(f"cooked smoke exited with code {proc.returncode}: {proc.stderr.strip()}")
    if not spec.evidence_path.is_file():
        return _fail(f"cooked smoke produced no evidence file at {spec.evidence_path}")

    try:
        payload = json.loads(spec.evidence_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        return _fail(f"invalid JSON evidence: {exc}")

    if not isinstance(payload, dict):
        return _fail("evidence root must be a JSON object")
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
