"""Tests for scripts/generate_pr_evidence.py and TestRun git provenance."""

from __future__ import annotations

from pathlib import Path

import yaml

from scripts.generate_pr_evidence import main, map_stage_status, render_pr_evidence_markdown


def test_map_stage_status_covers_all_runner_states() -> None:
    assert map_stage_status("passed") == "Passed"
    assert map_stage_status("failed") == "Failed"
    assert map_stage_status("timed_out") == "Failed"
    assert map_stage_status("interrupted") == "Failed"
    assert map_stage_status("blocked") == "Blocked"
    assert map_stage_status("not_run") == "Blocked"
    assert map_stage_status("skipped") == "Blocked"


def test_render_pr_evidence_markdown_distinguishes_passed_failed_blocked() -> None:
    summary = {
        "schema_version": 2,
        "git": {
            "commit": "abc1234",
            "branch": "feat/m0",
            "dirty": True,
            "dirty_files": ["README.md"],
        },
        "host": {
            "ue_executable": "C:/UE/UnrealEditor-Cmd.exe",
            "project": "E:/EmbodiedUE/engine/UERLHost.uproject",
        },
        "stages": [
            {
                "name": "Python",
                "status": "passed",
                "duration_s": 4.2,
                "returncode": 0,
                "command": ["pytest", "-q"],
                "detail": None,
            },
            {
                "name": "UE Automation",
                "status": "blocked",
                "duration_s": 0.0,
                "returncode": None,
                "command": None,
                "detail": "UE executable missing",
            },
        ],
    }
    md = render_pr_evidence_markdown(summary)
    assert "**Overall**: **Blocked** (Passed: 1, Failed: 0, Blocked: 1)" in md
    assert "`abc1234` (`feat/m0`, Working Tree: **Dirty**)" in md
    assert "| Python | **Passed** | 4.2s | 0 |  |" in md
    assert "| UE Automation | **Blocked** | 0.0s | - | UE executable missing |" in md
    assert "[Python] pytest -q" in md


def test_cli_strict_and_allow_blocked_exit_codes(tmp_path: Path) -> None:
    summary_path = tmp_path / "summary.yaml"
    output_path = tmp_path / "evidence.md"
    payload = {
        "schema_version": 2,
        "git": {"commit": "deadbeef", "branch": "main", "dirty": False, "dirty_files": []},
        "stages": [
            {"name": "Python", "status": "passed", "duration_s": 1.0, "returncode": 0},
            {"name": "UE E2E", "status": "blocked", "duration_s": 0.0, "returncode": None, "detail": "No UE"},
        ],
    }
    summary_path.write_text(yaml.safe_dump(payload, sort_keys=False), encoding="utf-8")

    assert main(["--summary", str(summary_path), "--strict"]) == 1
    assert main(["--summary", str(summary_path), "--strict", "--allow-blocked", "--output", str(output_path)]) == 0
    assert "**Blocked**" in output_path.read_text(encoding="utf-8")

    git_section = payload["git"]
    assert isinstance(git_section, dict)
    git_section["dirty"] = True
    summary_path.write_text(yaml.safe_dump(payload, sort_keys=False), encoding="utf-8")
    assert main(["--summary", str(summary_path), "--strict", "--allow-blocked"]) == 1


def test_render_pr_evidence_includes_behavior_metrics_and_visual_artifacts(tmp_path: Path) -> None:
    summary_path = tmp_path / "summary.yaml"
    behavior_path = tmp_path / "behavior.yaml"
    output_path = tmp_path / "evidence.md"
    summary_payload = {
        "schema_version": 2,
        "git": {"commit": "1234567", "branch": "feat/behavior", "dirty": False, "dirty_files": []},
        "stages": [{"name": "UE Verify", "status": "passed", "duration_s": 12.5, "returncode": 0}],
    }
    behavior_payload = {
        "policy": "/Game/Policies/DA_PhantomX_Walk",
        "phases": [
            {
                "phase_name": "Stand",
                "passed": True,
                "control_steps": 50,
                "target_forward_cm_per_sec": 0.0,
                "target_yaw_rate_deg_per_sec": 0.0,
                "summary": "height=18.2cm",
            },
            {
                "phase_name": "WalkForward",
                "passed": True,
                "control_steps": 100,
                "target_forward_cm_per_sec": 60.0,
                "target_yaw_rate_deg_per_sec": 0.0,
                "summary": "vx=58.4cm/s",
            },
        ],
    }
    summary_path.write_text(yaml.safe_dump(summary_payload, sort_keys=False), encoding="utf-8")
    behavior_path.write_text(yaml.safe_dump(behavior_payload, sort_keys=False), encoding="utf-8")

    rc = main(
        [
            "--summary",
            str(summary_path),
            "--behavior-report",
            str(behavior_path),
            "--artifact",
            "BossArena Contact Sheet=docs/media/contact_sheet.png",
            "--artifact",
            "Walk Clip=docs/media/phantomx-walk.mp4",
            "--output",
            str(output_path),
            "--strict",
        ]
    )
    assert rc == 0
    rendered = output_path.read_text(encoding="utf-8")
    assert "### Behavior Verification" in rendered
    assert "`/Game/Policies/DA_PhantomX_Walk`" in rendered
    assert "| WalkForward | **Passed** | 100 | 60.0 | 0.0 | vx=58.4cm/s |" in rendered
    assert "### Verification Artifacts" in rendered
    assert "![BossArena Contact Sheet](docs/media/contact_sheet.png)" in rendered
    assert "- **Walk Clip**: `docs/media/phantomx-walk.mp4`" in rendered
