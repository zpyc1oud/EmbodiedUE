"""Tests for scripts/generate_feature_map.py and docs/feature-map.yaml freshness."""

from __future__ import annotations

from pathlib import Path

from scripts.generate_feature_map import REPO_ROOT, build_feature_map, main


def test_checked_in_feature_map_is_up_to_date() -> None:
    assert main(["--root", str(REPO_ROOT), "--check"]) == 0


def test_feature_map_contains_core_surfaces() -> None:
    data = build_feature_map(REPO_ROOT)
    assert "train" in data["product_cli"]["commands"]
    assert "check" in data["dev_cli"]["routes"]
    assert "scale" in data["plan_operators"]
    assert "OPERATOR_REGISTRY_PARITY" in data["boundary_rules"]
    assert "UERLEngine" in data["ue_plugins"]
    assert "UERLPolicyVerifyCommandlet" in data["ue_commandlets"]


def test_feature_map_check_fails_when_stale(tmp_path: Path) -> None:
    out = tmp_path / "feature-map.yaml"
    assert main(["--root", str(REPO_ROOT), "--output", str(out), "--write"]) == 0
    assert main(["--root", str(REPO_ROOT), "--output", str(out), "--check"]) == 0
    out.write_text("schema_version: 999\n", encoding="utf-8")
    assert main(["--root", str(REPO_ROOT), "--output", str(out), "--check"]) == 1
