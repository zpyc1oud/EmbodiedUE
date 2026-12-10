"""Unit tests for scripts/check_slop.py ratchet evaluation and baseline tightening."""

from __future__ import annotations

import subprocess
from pathlib import Path

import pytest

from scripts import check_slop
from scripts.check_slop import evaluate_slop, tighten_baseline


def test_evaluate_slop_flags_new_regressions_and_allows_baselined_legacy() -> None:
    """New functions/files exceeding defaults fail while ratcheted legacy entries pass."""

    baseline = {
        "py_complexity": {"src/uerl/legacy.py::old_fn": 22},
        "cpp_complexity": {"engine/Plugins/A/Foo.cpp::LegacyTick": 40},
        "duplicate_blocks": {"src/uerl/legacy.py": 2},
        "py_reflection": {"src/uerl/legacy.py": 1},
    }
    measurements = {
        "py_complexity": {
            "src/uerl/legacy.py::old_fn": 22,
            "src/uerl/legacy.py::new_fn": 17,
        },
        "cpp_complexity": {
            "engine/Plugins/A/Foo.cpp::LegacyTick": 41,
        },
        "duplicate_blocks": {
            "src/uerl/legacy.py": 2,
            "src/uerl/clean.py": 1,
        },
        "py_reflection": {
            "src/uerl/legacy.py": 1,
            "src/uerl/clean.py": 1,
        },
        "duplicate_rate_pct": {"python": 1.5, "cpp": 3.0},
    }

    violations, tightenable = evaluate_slop(measurements, baseline)
    rules_and_targets = {(v.rule, v.target) for v in violations}
    assert rules_and_targets == {
        ("PY_COMPLEXITY_RATCHET", "src/uerl/legacy.py::new_fn"),
        ("CPP_COMPLEXITY_RATCHET", "engine/Plugins/A/Foo.cpp::LegacyTick"),
        ("DUPLICATE_BLOCK_RATCHET", "src/uerl/clean.py"),
        ("PY_REFLECTION_RATCHET", "src/uerl/clean.py"),
    }
    assert tightenable == []


def test_tighten_baseline_only_ratchets_downward_and_removes_cleared_entries() -> None:
    """--tighten lowers improved caps, removes cleared entries, and never increases caps."""

    baseline = {
        "py_complexity": {
            "src/uerl/a.py::improved": 25,
            "src/uerl/b.py::cleared": 19,
            "src/uerl/c.py::regressed": 18,
        },
        "duplicate_blocks": {
            "src/uerl/a.py": 4,
            "engine/Plugins/A/Foo.cpp": 5,
        },
        "py_reflection": {
            "src/uerl/a.py": 3,
        },
    }
    measurements = {
        "py_complexity": {
            "src/uerl/a.py::improved": 18,
            "src/uerl/c.py::regressed": 24,
        },
        "duplicate_blocks": {
            "src/uerl/a.py": 2,
        },
        "py_reflection": {},
    }

    tightened = tighten_baseline(measurements, baseline, lang="python")
    assert tightened["py_complexity"] == {
        "src/uerl/a.py::improved": 18,
        "src/uerl/c.py::regressed": 18,
    }
    assert tightened["duplicate_blocks"] == {
        "src/uerl/a.py": 2,
        "engine/Plugins/A/Foo.cpp": 5,
    }
    assert tightened["py_reflection"] == {}


def test_measure_cpp_complexity_raises_on_lizard_error(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """Non-warning lizard exit codes must fail loudly rather than silently passing."""

    cpp_file = tmp_path / "engine" / "Plugins" / "A" / "Foo.cpp"
    cpp_file.parent.mkdir(parents=True)
    cpp_file.write_text("int foo() { return 0; }\n", encoding="utf-8")

    def fake_run(*args: object, **kwargs: object) -> subprocess.CompletedProcess[str]:
        return subprocess.CompletedProcess(args=["lizard"], returncode=2, stdout="", stderr="boom")

    monkeypatch.setattr(subprocess, "run", fake_run)
    with pytest.raises(RuntimeError, match=r"lizard C\+\+ complexity failed"):
        check_slop._measure_cpp_complexity(tmp_path)


def test_measure_duplicates_raises_on_error_or_missing_summary(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """Duplicate measurement must raise when lizard crashes or omits the summary rate."""

    py_file = tmp_path / "src" / "uerl" / "a.py"
    py_file.parent.mkdir(parents=True)
    py_file.write_text("x = 1\n", encoding="utf-8")

    def fake_crash(*args: object, **kwargs: object) -> subprocess.CompletedProcess[str]:
        return subprocess.CompletedProcess(args=["lizard"], returncode=2, stdout="", stderr="crash")

    monkeypatch.setattr(subprocess, "run", fake_crash)
    with pytest.raises(RuntimeError, match="lizard duplicate check"):
        check_slop._measure_duplicates(tmp_path, "python", "src/uerl", suffixes=(".py",))

    def fake_empty(*args: object, **kwargs: object) -> subprocess.CompletedProcess[str]:
        return subprocess.CompletedProcess(args=["lizard"], returncode=0, stdout="", stderr="")

    monkeypatch.setattr(subprocess, "run", fake_empty)
    with pytest.raises(RuntimeError, match="produced no summary rate line"):
        check_slop._measure_duplicates(tmp_path, "python", "src/uerl", suffixes=(".py",))
