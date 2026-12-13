"""Tests for scripts/reports/generate_pr_evidence.py and TestRun git provenance."""

from __future__ import annotations

from pathlib import Path

import pytest
import yaml

from scripts.reports.generate_pr_evidence import main, map_stage_status, render_pr_evidence_markdown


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
        "git": {"commit": "deadbeef" * 5, "branch": "main", "dirty": False, "dirty_files": []},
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
        "git": {"commit": "abcd" * 16, "branch": "feat/behavior", "dirty": False, "dirty_files": []},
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
            "Physics Contact Sheet=docs/media/contact_sheet.png",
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
    assert "![Physics Contact Sheet](docs/media/contact_sheet.png)" in rendered
    assert "- **Walk Clip**: `docs/media/phantomx-walk.mp4`" in rendered


def _summary() -> dict[str, object]:
    return {
        "git": {"commit": "a" * 40, "branch": "HEAD", "dirty": False},
        "stages": [{"name": "Probe", "status": "passed", "returncode": 0}],
    }


@pytest.mark.parametrize(
    "git",
    [
        None,
        {},
        {"commit": "a" * 40},
        *({"commit": value, "dirty": False} for value in ("unavailable", None, "deadbeef", "0" * 40, "g" * 40)),
        *({"commit": "a" * 40, "dirty": value} for value in (True, "false", 0, None)),
        {"commit": "a" * 40, "dirty": False, "dirty_files": ["changed.py"]},
    ],
)
def test_unverified_git_is_not_strict_evidence(tmp_path: Path, capsys: pytest.CaptureFixture[str], git: object) -> None:
    payload = _summary()
    if git is None:
        del payload["git"]
    else:
        payload["git"] = git
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    args = ["--summary", str(path)]
    assert main(args) == 0
    md = capsys.readouterr().out
    assert "**Overall**: **Blocked**" in md and "git." in md
    assert main([*args, "--strict", "--allow-blocked"]) == 1
    assert capsys.readouterr().out == md


@pytest.mark.parametrize(
    "stage",
    [
        {"status": "passed"},
        *({"status": "passed", "returncode": rc} for rc in (None, 1, False, True, 0.0, "0")),
        *({"status": status, "returncode": 0} for status in ("failed", "timed_out", "interrupted")),
        {"status": "blocked", "returncode": 1},
    ],
)
def test_stage_failure_cannot_be_waived(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], stage: dict[str, object]
) -> None:
    payload = _summary()
    payload["stages"] = [{"name": "Worker", **stage}]
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    args = ["--summary", str(path)]
    assert main(args) == 1
    md = capsys.readouterr().out
    assert "**Overall**: **Failed**" in md and "| Worker | **Failed**" in md
    if stage["status"] == "passed":
        assert "returncode" in md
    assert main([*args, "--strict", "--allow-blocked"]) == 1
    assert render_pr_evidence_markdown(payload) == capsys.readouterr().out == md


@pytest.mark.parametrize("status", [None, "unknown", "not_run", "running", "skipped", "blocked"])
def test_allow_blocked_needs_a_pass_and_only_explicit_blockers(tmp_path: Path, status: str | None) -> None:
    payload = _summary()
    stages: list[dict[str, object]] = [{"name": "Host", "status": status, "detail": "Missing UE"}] if status else []
    if status not in {None, "blocked"}:
        stages.append({"name": "Python", "status": "passed", "returncode": 0})
    payload["stages"] = stages
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(["--summary", str(path), "--strict", "--allow-blocked"]) == 1


@pytest.mark.parametrize(
    ("embedded", "external", "source"),
    [
        ({"passed": False}, None, "behavior_metrics"),
        (None, {"status": "failed"}, "--behavior-report"),
        ({"passed": False}, {"passed": True}, "behavior_metrics"),
        ({"passed": True}, {"passed": False}, "--behavior-report"),
        ({"passed": True, "status": "failed"}, None, "behavior_metrics"),
        (None, {"passed": False, "status": "passed"}, "--behavior-report"),
        (None, {"passed": "false", "status": "passed"}, "--behavior-report"),
    ],
)
def test_behavior_failure_survives_both_sources(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
    embedded: dict[str, object] | None,
    external: dict[str, object] | None,
    source: str,
) -> None:
    def report(phase: dict[str, object]) -> dict[str, object]:
        return {"phases": [{"name": "walk", "control_steps": 1, **phase}]}

    payload = _summary()
    path = tmp_path / "summary.yaml"
    args = ["--summary", str(path), "--strict", "--allow-blocked"]
    if embedded is not None:
        payload["behavior_metrics"] = report(embedded)
    if external is not None:
        behavior = tmp_path / "behavior.yaml"
        behavior.write_text(yaml.safe_dump(report(external)), encoding="utf-8")
        args.extend(["--behavior-report", str(behavior)])
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(args) == 1
    md = capsys.readouterr().out
    assert "**Overall**: **Failed**" in md
    assert "| walk | **Failed** | 1 |" in md and source in md
    if embedded and external:
        assert "| walk | **Passed** | 1 |" in md
    out = tmp_path / "evidence.md"
    assert main([*args, "--output", str(out)]) == 1
    assert out.read_text(encoding="utf-8") == md


@pytest.mark.parametrize("text", ["", "null", "phases: []", "phases: [42]", "not: a-report", "phases: ["])
def test_invalid_explicit_behavior_is_not_optional(tmp_path: Path, text: str) -> None:
    summary = tmp_path / "summary.yaml"
    summary.write_text(yaml.safe_dump(_summary()), encoding="utf-8")
    external = tmp_path / "behavior.yaml"
    external.write_text(text, encoding="utf-8")
    assert main(["--summary", str(summary), "--strict", "--behavior-report", str(external)]) == 2


@pytest.mark.parametrize(
    ("passed", "status", "expected"),
    [(True, "Verified (Pass)", 0), (True, "Verification Failed", 1), (False, "Verified (Pass)", 1)],
)
def test_verify_commandlet_report_and_phase_must_agree(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], passed: bool, status: str, expected: int
) -> None:
    payload = _summary()
    report = {"passed": passed, "status": status, "phases": [{"phase_name": "Stand", "passed": True}]}
    payload["behavior_metrics"] = report
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(["--summary", str(path), "--strict"]) == expected
    md = capsys.readouterr().out
    assert ("**Overall**: **Passed**" in md) == (expected == 0)
    if expected:
        assert status in md and "behavior_metrics" in md


def test_verify_commandlet_startup_fault_is_a_failed_report(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    payload = _summary()
    payload["behavior_metrics"] = {
        "passed": False,
        "status": "Verification Failed",
        "fault_error": "Startup failed",
        "total_control_steps": 0,
        "phases": [],
    }
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(["--summary", str(path), "--strict", "--allow-blocked"]) == 1
    md = capsys.readouterr().out
    assert "**Overall**: **Failed**" in md and "Startup failed" in md
    assert "total_control_steps" not in md


@pytest.mark.parametrize("field", ["control_steps", "total_control_steps"])
@pytest.mark.parametrize(
    ("steps", "expected"),
    [(0, 1), (-1, 1), (False, 1), (True, 1), (None, 1), ("30", 1), (1, 0), (30, 0)],
)
def test_success_rejects_invalid_explicit_control_steps(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], field: str, steps: object, expected: int
) -> None:
    payload = _summary()
    phase: dict[str, object] = {"name": "HoldDefaults", "passed": True}
    report: dict[str, object] = {"passed": True, "phases": [phase]}
    target = phase if field == "control_steps" else report
    target[field] = steps
    payload["behavior_metrics"] = report
    path = tmp_path / "summary.yaml"
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(["--summary", str(path), "--strict", "--allow-blocked"]) == expected
    md = capsys.readouterr().out
    if expected:
        assert "**Overall**: **Failed**" in md and field in md
        if field == "control_steps":
            assert "| HoldDefaults | **Failed**" in md
    else:
        assert "| HoldDefaults | **Passed**" in md


@pytest.mark.parametrize("bad_file", ["summary.yaml", "behavior.yaml"])
def test_yaml_error_identifies_its_source(tmp_path: Path, capsys: pytest.CaptureFixture[str], bad_file: str) -> None:
    summary = tmp_path / "summary.yaml"
    summary.write_text(yaml.safe_dump(_summary()), encoding="utf-8")
    external = tmp_path / "behavior.yaml"
    (tmp_path / bad_file).write_text("phases: [", encoding="utf-8")
    assert main(["--summary", str(summary), "--behavior-report", str(external)]) == 2
    assert bad_file in capsys.readouterr().err


@pytest.mark.parametrize("source", ["behavior_metrics", "--behavior-report"])
@pytest.mark.parametrize(
    ("total", "expected"),
    [(0, 1), (-1, 1), (False, 1), (True, 1), (None, 1), ("1", 1), (1.0, 1), (1, 0)],
)
def test_phase_only_success_checks_explicit_total(
    tmp_path: Path, capsys: pytest.CaptureFixture[str], source: str, total: object, expected: int
) -> None:
    report = {"total_control_steps": total, "phases": [{"name": "Hold", "passed": True, "control_steps": 1}]}
    payload = _summary()
    path = tmp_path / "summary.yaml"
    args = ["--summary", str(path), "--strict", "--allow-blocked"]
    if source == "behavior_metrics":
        payload[source] = report
    else:
        external = tmp_path / "behavior.yaml"
        external.write_text(yaml.safe_dump(report), encoding="utf-8")
        args.extend([source, str(external)])
    path.write_text(yaml.safe_dump(payload), encoding="utf-8")
    assert main(args) == expected
    md = capsys.readouterr().out
    assert source in md and "| Hold | **Passed** | 1 |" in md
    if expected:
        assert "**Overall**: **Failed**" in md and "total_control_steps" in md
    else:
        assert "**Overall**: **Passed**" in md


def test_no_implicit_success_when_the_phase_failed() -> None:
    payload = _summary()
    payload["behavior_metrics"] = {
        "total_control_steps": 0,
        "phases": [{"name": "Hold", "passed": False, "summary": "Contact fault"}],
    }
    md = render_pr_evidence_markdown(payload)
    assert "**Overall**: **Failed**" in md and "| Hold | **Failed**" in md
    assert "Contact fault" in md and "total_control_steps" not in md
