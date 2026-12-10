"""Unit tests for scripts/check_slop.py ratchet evaluation and baseline tightening."""

from __future__ import annotations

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
