"""Ratcheted Python & C++ anti-slop quality gate for EmbodiedUE.

Wraps mature static analyzers (``ruff`` and ``lizard``) plus a narrow Python
reflection check behind a single per-function / per-file ratchet baseline
(``scripts/slop_baseline.json``). Every check runs on Linux without Unreal
Engine or Windows.

Rules:
  - PY_COMPLEXITY_RATCHET: Per-function McCabe complexity via ``ruff C901``
    (default max 15; legacy functions ratcheted individually).
  - CPP_COMPLEXITY_RATCHET: Per-function C++ CCN via header-free ``lizard``
    on production plugin sources (default max 20; Tests/ excluded).
  - DUPLICATE_BLOCK_RATCHET: Per-file duplicate code block occurrences via
    ``lizard -Eduplicate`` (default 0 for clean/new files, eliminating repo
    size dilution).
  - PY_REFLECTION_RATCHET: Per-file ``getattr``/``hasattr``/``setattr`` budget
    in ``src/uerl/`` (default 0; PEP 562 ``__init__.py`` lazy imports exempt).
"""

from __future__ import annotations

import argparse
import ast
import json
import re
import subprocess
import sys
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BASELINE_PATH = REPO_ROOT / "scripts" / "slop_baseline.json"
PY_TARGET_DIR = "src/uerl"
CPP_TARGET_DIR = "engine/Plugins"
CPP_SUFFIXES = (".h", ".hpp", ".cpp", ".cc")

DEFAULT_PY_CCN = 15
DEFAULT_CPP_CCN = 20
DEFAULT_DUPLICATE_BLOCKS = 0
DEFAULT_PY_REFLECTION = 0

_RUFF_C901_RE = re.compile(r"^`([^`]+)` is too complex \((\d+) > \d+\)$")
_LIZARD_WARN_RE = re.compile(r"^(.+?):(\d+): warning: (.+?) has \d+ NLOC, (\d+) CCN,")
_LIZARD_DUP_LINE_RE = re.compile(r"^([^:\s][^:]*):(\d+)\s*~\s*(\d+)$")
_LIZARD_DUP_RATE_RE = re.compile(r"Total duplicate rate:\s*([0-9.]+)%")
_REFLECTION_NAMES = frozenset({"getattr", "hasattr", "setattr"})


@dataclass(frozen=True, slots=True)
class SlopViolation:
    """Single actionable anti-slop gate finding."""

    rule: str
    target: str
    actual: int | float
    cap: int | float
    fix: str


def _rel(repo_root: Path, path_str: str) -> str:
    p = Path(path_str)
    if p.is_absolute():
        return p.resolve().relative_to(repo_root.resolve()).as_posix()
    return p.as_posix()


def _lizard_cmd() -> list[str]:
    return [sys.executable, "-m", "lizard"]


def _measure_py_complexity(repo_root: Path) -> dict[str, int]:
    """Return {rel_path::func_name: mccabe_ccn} for all Python functions > DEFAULT_PY_CCN."""

    res = subprocess.run(
        [
            "ruff",
            "check",
            "--no-cache",
            "--select",
            "C901",
            "--config",
            f"lint.mccabe.max-complexity = {DEFAULT_PY_CCN}",
            "--output-format",
            "json",
            PY_TARGET_DIR,
        ],
        cwd=repo_root,
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode not in (0, 1):
        raise RuntimeError(f"ruff C901 failed ({res.returncode}): {res.stderr.strip()}")
    raw_items: list[dict[str, Any]] = json.loads(res.stdout) if res.stdout.strip() else []
    measured: dict[str, int] = {}
    for item in raw_items:
        match = _RUFF_C901_RE.match(str(item.get("message", "")))
        if not match:
            continue
        func_name, score_str = match.group(1), match.group(2)
        key = f"{_rel(repo_root, str(item['filename']))}::{func_name}"
        score = int(score_str)
        measured[key] = max(measured.get(key, 0), score)
    return dict(sorted(measured.items()))


def _measure_cpp_complexity(repo_root: Path) -> dict[str, int]:
    """Return {rel_path::func_name: ccn} for C++ production functions > DEFAULT_CPP_CCN."""

    files = _sorted_source_files(repo_root, CPP_TARGET_DIR, CPP_SUFFIXES, exclude_dir="Tests")
    if not files:
        return {}
    res = subprocess.run(
        [
            *_lizard_cmd(),
            "-l",
            "cpp",
            "-C",
            str(DEFAULT_CPP_CCN),
            "-w",
            *files,
        ],
        cwd=repo_root,
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode not in (0, 1):
        raise RuntimeError(f"lizard C++ complexity failed ({res.returncode}): {res.stderr.strip()}")
    measured: dict[str, int] = {}
    for line in res.stdout.splitlines():
        match = _LIZARD_WARN_RE.match(line.strip())
        if not match:
            continue
        file_str, _line_no, func_name, ccn_str = match.groups()
        key = f"{_rel(repo_root, file_str)}::{func_name}"
        ccn = int(ccn_str)
        measured[key] = max(measured.get(key, 0), ccn)
    return dict(sorted(measured.items()))


def _sorted_source_files(
    repo_root: Path, target_dir: str, suffixes: tuple[str, ...], exclude_dir: str | None = None
) -> list[str]:
    """Return deterministic, lexicographically sorted relative file paths for lizard."""

    root = repo_root / target_dir
    if not root.is_dir():
        return []
    files: list[str] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.suffix not in suffixes:
            continue
        if exclude_dir is not None and exclude_dir in path.parts:
            continue
        files.append(path.relative_to(repo_root).as_posix())
    return files


def _measure_duplicates(
    repo_root: Path,
    lang: str,
    target_dir: str,
    *,
    suffixes: tuple[str, ...],
    exclude_dir: str | None = None,
) -> tuple[dict[str, int], float]:
    """Return ({rel_path: duplicate_block_occurrences}, total_duplicate_rate_pct)."""

    files = _sorted_source_files(repo_root, target_dir, suffixes, exclude_dir=exclude_dir)
    if not files:
        return {}, 0.0
    cmd = [*_lizard_cmd(), "-l", lang, "-Eduplicate", *files]
    res = subprocess.run(cmd, cwd=repo_root, capture_output=True, text=True, check=False)
    if res.returncode not in (0, 1):
        raise RuntimeError(f"lizard duplicate check ({lang}) failed ({res.returncode}): {res.stderr.strip()}")

    counts: Counter[str] = Counter()
    in_block = False
    rate: float | None = None
    for line in res.stdout.splitlines():
        stripped = line.strip()
        if stripped == "Duplicate block:":
            in_block = True
            continue
        if in_block and stripped.startswith("^"):
            in_block = False
            continue
        if in_block:
            match = _LIZARD_DUP_LINE_RE.match(stripped)
            if match:
                counts[_rel(repo_root, match.group(1))] += 1
        rate_match = _LIZARD_DUP_RATE_RE.search(stripped)
        if rate_match:
            rate = float(rate_match.group(1))
    if rate is None:
        raise RuntimeError(
            f"lizard duplicate check ({lang}) produced no summary rate line (stderr={res.stderr.strip()!r})"
        )
    return dict(sorted(counts.items())), rate


def _is_pep562_lazy_init_getattr(path: Path, node: ast.Call, parents: dict[ast.AST, ast.AST]) -> bool:
    """Exempt standard PEP 562 module-level __getattr__ lazy exports in __init__.py."""

    if path.name != "__init__.py":
        return False
    cur: ast.AST | None = node
    while cur is not None:
        if isinstance(cur, ast.FunctionDef) and cur.name == "__getattr__":
            return True
        cur = parents.get(cur)
    return False


def _measure_py_reflection(repo_root: Path) -> dict[str, int]:
    """Return {rel_path: count} for getattr/hasattr/setattr calls in src/uerl/."""

    src_dir = repo_root / "src" / "uerl"
    if not src_dir.is_dir():
        return {}
    measured: dict[str, int] = {}
    for py_file in sorted(src_dir.rglob("*.py")):
        tree = ast.parse(py_file.read_text(encoding="utf-8-sig"), filename=str(py_file))
        parents = {child: parent for parent in ast.walk(tree) for child in ast.iter_child_nodes(parent)}
        count = 0
        for node in ast.walk(tree):
            if (
                isinstance(node, ast.Call)
                and isinstance(node.func, ast.Name)
                and node.func.id in _REFLECTION_NAMES
                and not _is_pep562_lazy_init_getattr(py_file, node, parents)
            ):
                count += 1
        if count > 0:
            measured[_rel(repo_root, str(py_file))] = count
    return measured


def collect_measurements(repo_root: Path, lang: str) -> dict[str, Any]:
    """Collect current measurements for selected language(s)."""

    data: dict[str, Any] = {}
    dup_blocks: dict[str, int] = {}
    dup_rates: dict[str, float] = {}
    if lang in ("all", "python"):
        data["py_complexity"] = _measure_py_complexity(repo_root)
        data["py_reflection"] = _measure_py_reflection(repo_root)
        py_blocks, py_rate = _measure_duplicates(repo_root, "python", PY_TARGET_DIR, suffixes=(".py",))
        dup_blocks.update(py_blocks)
        dup_rates["python"] = py_rate
    if lang in ("all", "cpp"):
        data["cpp_complexity"] = _measure_cpp_complexity(repo_root)
        cpp_blocks, cpp_rate = _measure_duplicates(
            repo_root, "cpp", CPP_TARGET_DIR, suffixes=CPP_SUFFIXES, exclude_dir="Tests"
        )
        dup_blocks.update(cpp_blocks)
        dup_rates["cpp"] = cpp_rate
    data["duplicate_blocks"] = dict(sorted(dup_blocks.items()))
    data["duplicate_rate_pct"] = dup_rates
    return data


def _check_int_ratchet(
    *,
    rule: str,
    measured: dict[str, int],
    baseline: dict[str, int],
    default_cap: int,
    fix: str,
    scope_keys: set[str] | None = None,
) -> tuple[list[SlopViolation], list[str]]:
    violations: list[SlopViolation] = []
    tightenable: list[str] = []
    for target, actual in measured.items():
        cap = baseline.get(target, default_cap)
        if actual > cap:
            violations.append(SlopViolation(rule, target, actual, cap, fix))
    for target, cap in sorted(baseline.items()):
        if scope_keys is not None and target not in scope_keys:
            continue
        actual = measured.get(target, 0)
        if actual < cap:
            target_next = str(actual) if actual > default_cap else f"<={default_cap} (remove)"
            tightenable.append(f"{rule} {target}: {cap} -> {target_next}")
    return violations, tightenable


def _duplicate_scope_keys(baseline: dict[str, int], lang: str) -> set[str] | None:
    if lang == "all":
        return None
    if lang == "python":
        return {k for k in baseline if k.endswith(".py")}
    return {k for k in baseline if not k.endswith(".py")}


def evaluate_slop(
    measurements: dict[str, Any],
    baseline: dict[str, Any],
    *,
    lang: str = "all",
) -> tuple[list[SlopViolation], list[str]]:
    """Compare live measurements against the ratchet baseline."""

    violations: list[SlopViolation] = []
    tightenable: list[str] = []

    if "py_complexity" in measurements:
        v, t = _check_int_ratchet(
            rule="PY_COMPLEXITY_RATCHET",
            measured=measurements["py_complexity"],
            baseline=baseline.get("py_complexity", {}),
            default_cap=DEFAULT_PY_CCN,
            fix=(
                f"Extract cohesive helpers or table-driven dispatch so McCabe complexity <= {DEFAULT_PY_CCN} "
                "(or <= ratcheted baseline for legacy functions)."
            ),
        )
        violations.extend(v)
        tightenable.extend(t)

    if "cpp_complexity" in measurements:
        v, t = _check_int_ratchet(
            rule="CPP_COMPLEXITY_RATCHET",
            measured=measurements["cpp_complexity"],
            baseline=baseline.get("cpp_complexity", {}),
            default_cap=DEFAULT_CPP_CCN,
            fix=(
                f"Split helper functions or early-return guards so C++ CCN <= {DEFAULT_CPP_CCN} "
                "(or <= ratcheted baseline for legacy functions)."
            ),
        )
        violations.extend(v)
        tightenable.extend(t)

    if "py_reflection" in measurements:
        v, t = _check_int_ratchet(
            rule="PY_REFLECTION_RATCHET",
            measured=measurements["py_reflection"],
            baseline=baseline.get("py_reflection", {}),
            default_cap=DEFAULT_PY_REFLECTION,
            fix=(
                "Replace getattr/hasattr/setattr duck-typing with an explicit "
                "@runtime_checkable Protocol or typed attribute."
            ),
        )
        violations.extend(v)
        tightenable.extend(t)

    if "duplicate_blocks" in measurements:
        dup_base: dict[str, int] = baseline.get("duplicate_blocks", {})
        v, t = _check_int_ratchet(
            rule="DUPLICATE_BLOCK_RATCHET",
            measured=measurements["duplicate_blocks"],
            baseline=dup_base,
            default_cap=DEFAULT_DUPLICATE_BLOCKS,
            fix="Extract shared helpers instead of duplicating code blocks (run `lizard -Eduplicate` to inspect).",
            scope_keys=_duplicate_scope_keys(dup_base, lang),
        )
        violations.extend(v)
        tightenable.extend(t)

    return violations, tightenable


def tighten_baseline(measurements: dict[str, Any], baseline: dict[str, Any], *, lang: str = "all") -> dict[str, Any]:
    """Return a copy of baseline with improved entries ratcheted downward (never increased)."""

    updated: dict[str, Any] = json.loads(json.dumps(baseline))
    for section, default_cap in (
        ("py_complexity", DEFAULT_PY_CCN),
        ("cpp_complexity", DEFAULT_CPP_CCN),
        ("py_reflection", DEFAULT_PY_REFLECTION),
        ("duplicate_blocks", DEFAULT_DUPLICATE_BLOCKS),
    ):
        if section not in measurements:
            continue
        sec_base: dict[str, int] = dict(updated.get(section, {}))
        sec_meas: dict[str, int] = measurements[section]
        scope_keys = _duplicate_scope_keys(sec_base, lang) if section == "duplicate_blocks" else None
        new_sec: dict[str, int] = {}
        for target, old_cap in sorted(sec_base.items()):
            if scope_keys is not None and target not in scope_keys:
                new_sec[target] = old_cap
                continue
            actual = sec_meas.get(target, 0)
            if actual > default_cap:
                new_sec[target] = min(old_cap, actual)
        updated[section] = new_sec
    return updated


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint for EmbodiedUE anti-slop ratchet checks."""

    parser = argparse.ArgumentParser(description="Run ratcheted Python/C++ anti-slop quality gates.")
    parser.add_argument("--lang", choices=("all", "python", "cpp"), default="all")
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE_PATH)
    parser.add_argument("--init-baseline", action="store_true", help="Write current measurements as initial baseline.")
    parser.add_argument("--tighten", action="store_true", help="Ratchet baseline caps downward where code improved.")
    args = parser.parse_args(argv)

    measurements = collect_measurements(REPO_ROOT, args.lang)

    if args.init_baseline:
        initial = {
            "defaults": {
                "py_complexity_max_ccn": DEFAULT_PY_CCN,
                "cpp_complexity_max_ccn": DEFAULT_CPP_CCN,
                "duplicate_blocks_max_per_file": DEFAULT_DUPLICATE_BLOCKS,
                "py_reflection_max_per_file": DEFAULT_PY_REFLECTION,
            },
            "py_complexity": measurements.get("py_complexity", {}),
            "cpp_complexity": measurements.get("cpp_complexity", {}),
            "duplicate_blocks": measurements.get("duplicate_blocks", {}),
            "py_reflection": measurements.get("py_reflection", {}),
        }
        args.baseline.write_text(json.dumps(initial, indent=2, sort_keys=False) + "\n", encoding="utf-8")
        print(f"[OK] Wrote initial slop baseline to {_rel(REPO_ROOT, str(args.baseline))}")
        return 0

    if not args.baseline.is_file():
        print(f"[ERROR] Baseline file not found: {args.baseline}. Run with --init-baseline first.", file=sys.stderr)
        return 2

    baseline: dict[str, Any] = json.loads(args.baseline.read_text(encoding="utf-8"))
    if args.tighten:
        tightened = tighten_baseline(measurements, baseline, lang=args.lang)
        args.baseline.write_text(json.dumps(tightened, indent=2, sort_keys=False) + "\n", encoding="utf-8")
        print(f"[OK] Tightened slop baseline in {_rel(REPO_ROOT, str(args.baseline))}")
        return 0

    violations, tightenable = evaluate_slop(measurements, baseline, lang=args.lang)
    for v in violations:
        print(f"[ERROR] {v.rule} {v.target}: actual={v.actual} > budget={v.cap}")
        print(f"  fix: {v.fix}")

    if tightenable:
        print(f"[INFO] {len(tightenable)} baseline entry(ies) can be tightened (run with --tighten):")
        for line in tightenable[:10]:
            print(f"  - {line}")

    dup_summary = ", ".join(f"{k}={v:.2f}%" for k, v in measurements.get("duplicate_rate_pct", {}).items())
    if violations:
        print(f"[FAIL] {len(violations)} anti-slop violation(s) ({dup_summary}).")
        return 1
    print(f"[PASS] Anti-slop gates passed ({dup_summary}).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
