"""Generate CONTRIBUTING-compliant PR validation evidence Markdown from summary.yaml."""

from __future__ import annotations

import argparse
import re
import sys
from collections import Counter
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import Literal, cast

import yaml

EvidenceStatus = Literal["Passed", "Failed", "Blocked"]
_IMAGE_SUFFIXES = frozenset({".png", ".jpg", ".jpeg", ".webp", ".gif"})


def map_stage_status(raw_status: str) -> EvidenceStatus:
    """Map runner stage states strictly onto Passed / Failed / Blocked."""

    normalized = raw_status.strip().lower()
    if normalized == "passed":
        return "Passed"
    if normalized in {"failed", "timed_out", "interrupted"}:
        return "Failed"
    return "Blocked"


def _as_mapping(value: object, name: str) -> Mapping[str, object]:
    if not isinstance(value, Mapping):
        raise ValueError(f"summary field '{name}' must be a mapping")
    return cast(Mapping[str, object], value)


def _as_stages(value: object) -> Sequence[Mapping[str, object]]:
    if not isinstance(value, list) or not all(isinstance(item, Mapping) for item in value):
        raise ValueError("summary field 'stages' must be a list of stage mappings")
    return cast(Sequence[Mapping[str, object]], value)


def _escape_cell(text: str) -> str:
    return text.replace("|", "\\|").replace("\n", " ")


def _format_float_cell(value: object) -> str:
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        return f"{float(value):.1f}"
    return "-"


def _step_count_error(item: Mapping[str, object], key: str) -> str:
    steps = item.get(key)
    if key in item and (type(steps) is not int or steps <= 0):
        return f"passed requires positive integer {key}; got {steps!r}"
    return ""


def _behavior_error(item: Mapping[str, object], steps_key: str) -> str:
    if "passed" not in item and "status" not in item and not item.get("fault_error"):
        return "missing passed/status"
    status = str(item.get("status", "passed")).strip().lower()
    if item.get("passed", True) is True and status in {"passed", "verified (pass)"} and not item.get("fault_error"):
        return _step_count_error(item, steps_key)
    return ", ".join(f"{key}={item[key]}" for key in ("passed", "status", "fault_error") if key in item)


def _render_behavior_metrics(behavior_metrics: object, source: str) -> tuple[list[str], list[EvidenceStatus]]:
    lines = ["", f"### Behavior Verification (`{source}`)"]
    statuses: list[EvidenceStatus] = []
    phases: object = behavior_metrics
    inferred_pass_error = ""
    if isinstance(behavior_metrics, Mapping):
        raw_policy = behavior_metrics.get("policy") or behavior_metrics.get("asset")
        if raw_policy is not None:
            lines.extend(["", f"- **Policy Asset**: `{raw_policy}`"])
        if "passed" in behavior_metrics or "status" in behavior_metrics or behavior_metrics.get("fault_error"):
            error = _behavior_error(behavior_metrics, "total_control_steps")
            if error:
                statuses.append("Failed")
                lines.append(f"- **Report**: **Failed** ({error})")
        else:
            inferred_pass_error = _step_count_error(behavior_metrics, "total_control_steps")
        phases = behavior_metrics.get("phases")
    if not isinstance(phases, list) or (not phases and not statuses):
        raise ValueError(f"{source} requires a non-empty list of phases")
    if not phases:
        return lines, statuses
    lines.extend(
        [
            "",
            "| Phase | Status | Steps | Target Fwd (cm/s) | Target Yaw (deg/s) | Summary |",
            "|---|---|---:|---:|---:|---|",
        ]
    )
    for index, phase in enumerate(phases):
        item = _as_mapping(phase, f"{source}.phases[{index}]")
        phase_name = str(item.get("phase_name") or item.get("name") or "<unnamed>")
        error = _behavior_error(item, "control_steps")
        status: EvidenceStatus = "Failed" if error else "Passed"
        statuses.append(status)
        steps = item.get("control_steps")
        steps_text = str(steps) if isinstance(steps, int) and not isinstance(steps, bool) else "-"
        fwd_text = _format_float_cell(item.get("target_forward_cm_per_sec"))
        yaw_text = _format_float_cell(item.get("target_yaw_rate_deg_per_sec"))
        summary_text = _escape_cell("; ".join(filter(None, (error, str(item.get("summary") or "")))))
        lines.append(
            f"| {_escape_cell(phase_name)} | **{status}** | {steps_text} | {fwd_text} | {yaw_text} | {summary_text} |"
        )
    if inferred_pass_error and "Failed" not in statuses:
        statuses.append("Failed")
        lines.extend(["", f"- **Report**: **Failed** ({inferred_pass_error})"])
    return lines, statuses


def _render_artifacts(artifacts: object) -> list[str]:
    if not isinstance(artifacts, list) or not artifacts:
        return []
    entries: list[tuple[str, str]] = []
    for item in artifacts:
        if isinstance(item, str) and item.strip():
            path = item.strip()
            entries.append((Path(path).name or path, path))
        elif isinstance(item, Mapping):
            raw_path = item.get("path") or item.get("url")
            if isinstance(raw_path, str) and raw_path.strip():
                path = raw_path.strip()
                label = str(item.get("label") or Path(path).name or path)
                entries.append((label, path))
    if not entries:
        return []

    lines = ["", "### Verification Artifacts", ""]
    for label, path in entries:
        suffix = Path(path.split("?", 1)[0]).suffix.lower()
        if suffix in _IMAGE_SUFFIXES:
            lines.append(f"- **{label}**: `{path}`")
            lines.append(f"  ![{label}]({path})")
        else:
            lines.append(f"- **{label}**: `{path}`")
    return lines


def render_pr_evidence_markdown(
    summary: Mapping[str, object],
    *,
    title: str = "Validation Evidence",
    include_commands: bool = True,
    behavior_metrics: object = None,
    artifacts: Sequence[Mapping[str, str]] | None = None,
) -> str:
    """Render one deterministic PR validation Markdown block from a summary payload."""

    return _render_evidence(
        summary,
        title=title,
        include_commands=include_commands,
        behavior_metrics=behavior_metrics,
        artifacts=artifacts,
        strict=False,
        allow_blocked=False,
    )[0]


def _render_evidence(
    summary: Mapping[str, object],
    *,
    title: str,
    include_commands: bool,
    behavior_metrics: object,
    artifacts: Sequence[Mapping[str, str]] | None,
    strict: bool,
    allow_blocked: bool,
) -> tuple[str, int]:
    stages = _as_stages(summary.get("stages"))
    raw_git = summary.get("git")
    git_info: Mapping[str, object] = _as_mapping(raw_git, "git") if raw_git is not None else {}
    commit = git_info.get("commit")
    branch = str(git_info.get("branch") or "unavailable")
    dirty = git_info.get("dirty")
    dirty_files = git_info.get("dirty_files", [])
    issues: list[str] = []
    if (
        not isinstance(commit, str)
        or not re.fullmatch(r"[0-9a-fA-F]{40}(?:[0-9a-fA-F]{24})?", commit)
        or not commit.strip("0")
    ):
        issues.append("git.commit must be a full, nonzero SHA")
    if dirty is not False:
        issues.append("git.dirty must be false")
    elif dirty_files != []:
        issues.append("git.dirty_files conflicts with git.dirty=false")
    dirty_label = "Dirty" if dirty is True else ("Unknown" if issues else "Clean")

    if not stages:
        issues.append("No stages recorded")
    stage_lines: list[str] = []
    commands: list[str] = []
    statuses: list[EvidenceStatus] = []
    for stage in stages:
        name = str(stage.get("name") or "<unnamed>")
        raw_status = str(stage.get("status") or "not_run")
        status = map_stage_status(raw_status)
        rc = stage.get("returncode")
        detail = str(stage.get("detail") or "")
        if status == "Passed" and (type(rc) is not int or rc != 0):
            status = "Failed"
            detail = f"passed requires integer returncode 0; got {rc!r}"
        elif status == "Blocked":
            if rc is not None:
                status = "Failed"
                detail = f"{raw_status} conflicts with returncode {rc!r}"
            elif raw_status.strip().lower() != "blocked":
                issues.append(f"{name}: status={raw_status} is not an explicit blocker")
        statuses.append(status)
        duration = stage.get("duration_s")
        duration_text = f"{float(duration):.1f}s" if isinstance(duration, (int, float)) else "-"
        rc_text = str(rc) if rc is not None else "-"
        if status != "Passed" and not detail:
            detail = raw_status
        stage_lines.append(
            f"| {_escape_cell(name)} | **{status}** | {duration_text} | {rc_text} | {_escape_cell(detail)} |"
        )
        cmd = stage.get("command")
        if include_commands and isinstance(cmd, list) and cmd:
            commands.append(f"[{name}] {' '.join(str(part) for part in cmd)}")

    allow_partial = allow_blocked and "Passed" in statuses and not issues
    reports: dict[str, object] = {}
    if "behavior_metrics" in summary:
        reports["behavior_metrics"] = summary["behavior_metrics"]
    if behavior_metrics is not None:
        reports["--behavior-report"] = behavior_metrics
    behavior_lines: list[str] = []
    for source, report in reports.items():
        section, results = _render_behavior_metrics(report, source)
        behavior_lines.extend(section)
        statuses.extend(results)

    counts = Counter(statuses)
    overall: EvidenceStatus
    if counts["Failed"]:
        overall = "Failed"
    elif issues or counts["Blocked"]:
        overall = "Blocked"
    else:
        overall = "Passed"
    exit_code = int(overall == "Failed" or (strict and overall == "Blocked" and not allow_partial))

    lines = [
        f"## {title}",
        "",
        f"- **Overall**: **{overall}** "
        f"(Passed: {counts['Passed']}, Failed: {counts['Failed']}, Blocked: {counts['Blocked']})",
        f"- **Git Commit**: `{commit or 'unavailable'}` (`{branch}`, Working Tree: **{dirty_label}**)",
    ]
    lines.extend(f"- **Evidence gap**: {issue}" for issue in issues)
    if isinstance(dirty_files, list) and dirty_files:
        preview = ", ".join(f"`{item}`" for item in dirty_files[:10])
        suffix = f" (+{len(dirty_files) - 10} more)" if len(dirty_files) > 10 else ""
        lines.append(f"- **Dirty Paths**: {preview}{suffix}")

    host = summary.get("host")
    if isinstance(host, Mapping):
        ue_exe = host.get("ue_executable")
        project = host.get("project")
        if ue_exe or project:
            lines.append(f"- **UE Host**: `{ue_exe or '-'}` | Project: `{project or '-'}`")

    lines.extend(
        [
            "",
            "| Stage | Status | Duration | Exit | Detail |",
            "|---|---|---:|---:|---|",
        ]
    )
    lines.extend(stage_lines)
    lines.extend(behavior_lines)

    merged_artifacts: list[object] = []
    raw_summary_artifacts = summary.get("artifacts")
    if isinstance(raw_summary_artifacts, list):
        merged_artifacts.extend(raw_summary_artifacts)
    if artifacts:
        merged_artifacts.extend(artifacts)
    lines.extend(_render_artifacts(merged_artifacts))

    if commands:
        lines.extend(
            ["", "<details>", "<summary>Executed commands</summary>", "", "```text", *commands, "```", "</details>"]
        )

    return "\n".join(lines) + "\n", exit_code


def _parse_artifact_specs(raw_specs: Sequence[str] | None) -> list[dict[str, str]]:
    parsed: list[dict[str, str]] = []
    if not raw_specs:
        return parsed
    for spec in raw_specs:
        if "=" in spec:
            label, path = spec.split("=", 1)
            parsed.append({"label": label.strip() or Path(path.strip()).name, "path": path.strip()})
        else:
            path = spec.strip()
            parsed.append({"label": Path(path).name or path, "path": path})
    return parsed


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--summary", required=True, type=Path, help="Input summary.yaml file.")
    parser.add_argument("--output", type=Path, default=None, help="Output Markdown path (default: stdout).")
    parser.add_argument("--title", default="Validation Evidence", help="Markdown section heading.")
    parser.add_argument("--no-commands", action="store_true", help="Omit executed commands block.")
    parser.add_argument(
        "--behavior-report",
        type=Path,
        default=None,
        help="Optional YAML/JSON behavior verification report (matching UERLPolicyBehaviorVerifier phases).",
    )
    parser.add_argument(
        "--artifact",
        action="append",
        dest="artifacts",
        help="Optional verification artifact as 'Label=path/or/url' or 'path/or/url' (repeatable).",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Require a clean revision and passing stages and behavior reports.",
    )
    parser.add_argument(
        "--allow-blocked",
        action="store_true",
        help="With --strict, permit explicit blockers alongside passed stages on a verified clean revision.",
    )
    args = parser.parse_args(argv)

    try:
        with args.summary.open(encoding="utf-8") as stream:
            summary = _as_mapping(yaml.safe_load(stream), "root")
        behavior_metrics = None
        if args.behavior_report is not None:
            with args.behavior_report.open(encoding="utf-8") as stream:
                behavior_metrics = yaml.safe_load(stream)
            if behavior_metrics is None:
                raise ValueError("--behavior-report is empty")
        markdown, exit_code = _render_evidence(
            summary,
            strict=args.strict,
            allow_blocked=args.allow_blocked,
            title=args.title,
            include_commands=not args.no_commands,
            behavior_metrics=behavior_metrics,
            artifacts=_parse_artifact_specs(args.artifacts),
        )
    except (OSError, ValueError, yaml.YAMLError) as exc:
        print(f"[FAIL] Cannot generate PR evidence: {exc}", file=sys.stderr)
        return 2

    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(markdown, encoding="utf-8")
    else:
        print(markdown, end="")
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
