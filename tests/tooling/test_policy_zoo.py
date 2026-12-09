"""Unit tests for policy_zoo/catalog.yaml and scripts/validate_policy_zoo.py."""

from __future__ import annotations

from pathlib import Path

from scripts.validate_policy_zoo import DEFAULT_CATALOG, REPO_ROOT, validate_catalog


def test_repo_policy_zoo_catalog_is_valid() -> None:
    errors = validate_catalog(DEFAULT_CATALOG, REPO_ROOT)
    assert errors == [], f"Unexpected catalog validation errors: {errors}"


def test_validate_catalog_rejects_missing_bundled_file(tmp_path: Path) -> None:
    catalog = tmp_path / "catalog.yaml"
    catalog.write_text(
        """
schema_version: 1
policies:
  - id: broken-bundled
    robot: phantomx
    task: phantomx_walk
    version: "0.1.0"
    status: bundled
    summary: "Missing file test"
    repo_files:
      - "does/not/exist.uasset"
    control_hz: 50
    target_fps_cadence: "60 FPS"
    eval_card:
      terrain: "flat"
      command_channels: []
      tracking_rmse_mps: null
      survival_rate: null
      notes: "test"
""",
        encoding="utf-8",
    )
    errors = validate_catalog(catalog, tmp_path)
    assert any("missing bundled repo file" in err for err in errors)


def test_validate_catalog_rejects_duplicate_ids_and_bad_status(tmp_path: Path) -> None:
    asset = tmp_path / "sample.uasset"
    asset.write_bytes(b"stub")
    catalog = tmp_path / "catalog.yaml"
    catalog.write_text(
        """
schema_version: 1
policies:
  - id: dup-policy
    robot: phantomx
    task: phantomx_walk
    version: "0.1.0"
    status: bundled
    summary: "First"
    repo_files: ["sample.uasset"]
    control_hz: 50
    target_fps_cadence: "60 FPS"
    eval_card:
      terrain: "flat"
      command_channels: []
      tracking_rmse_mps: null
      survival_rate: null
      notes: "ok"
  - id: dup-policy
    robot: phantomx
    task: phantomx_walk
    version: "0.1.0"
    status: unknown_state
    summary: "Second"
    repo_files: []
    control_hz: -1
    target_fps_cadence: "60 FPS"
    eval_card:
      terrain: "flat"
      command_channels: []
      tracking_rmse_mps: null
      survival_rate: null
      notes: "bad"
""",
        encoding="utf-8",
    )
    errors = validate_catalog(catalog, tmp_path)
    assert any("duplicate policy id" in err for err in errors)
    assert any("invalid status" in err for err in errors)
    assert any("control_hz" in err for err in errors)
