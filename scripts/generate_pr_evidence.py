"""Generate CONTRIBUTING-compliant PR validation evidence Markdown from summary.yaml."""

from __future__ import annotations

import argparse
import sys
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import Literal, cast

import yaml

EvidenceStatus = Literal["Passed", "Failed", "Blocked"]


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


def render_pr_evidence_markdown(
    summary: Mapping[str, object],
    *,
    title: str = "Validation Evidence",
    include_commands: bool = True,
) -> str:
    """Render one deterministic PR validation Markdown block from a summary payload."""

    stages = _as_stages(summary.get("stages"))
    raw_git = summary.get("git")
    git_info: Mapping[str, object] = _as_mapping(raw_git, "git") if raw_git is not None else {}

    commit = str(git_info.get("commit") or "unavailable")
    branch = str(git_info.get("branch") or "unavailable")
    dirty_raw = git_info.get("dirty")
    dirty_label = "Unknown" if dirty_raw is None else ("Dirty" if bool(dirty_raw) else "Clean")
    dirty_files = git_info.get("dirty_files")

    mapped_rows: list[tuple[str, EvidenceStatus, str, str, str, list[str] | None]] = []
    counts: dict[EvidenceStatus, int] = {"Passed": 0, "Failed": 0, "Blocked": 0}
    for stage in stages:
        name = str(stage.get("name") or "<unnamed>")
        raw_status = str(stage.get("status") or "not_run")
        evidence_status = map_stage_status(raw_status)
        counts[evidence_status] += 1
        duration = stage.get("duration_s")
        duration_text = f"{float(duration):.1f}s" if isinstance(duration, (int, float)) else "-"
        rc = stage.get("returncode")
        rc_text = str(rc) if rc is not None else "-"
        detail = str(stage.get("detail") or (raw_status if evidence_status != "Passed" else ""))
        cmd_raw = stage.get("command")
        cmd = [str(part) for part in cmd_raw] if isinstance(cmd_raw, list) else None
        mapped_rows.append((name, evidence_status, duration_text, rc_text, detail, cmd))

    overall: EvidenceStatus
    if counts["Failed"] > 0:
        overall = "Failed"
    elif counts["Blocked"] > 0 or not mapped_rows:
        overall = "Blocked"
    else:
        overall = "Passed"

    lines = [
        f"## {title}",
        "",
        f"- **Overall**: **{overall}** "
        f"(Passed: {counts['Passed']}, Failed: {counts['Failed']}, Blocked: {counts['Blocked']})",
        f"- **Git Commit**: `{commit}` (`{branch}`, Working Tree: **{dirty_label}**)",
    ]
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
    for name, status, duration_text, rc_text, detail, _ in mapped_rows:
        escaped_detail = detail.replace("|", "\\|").replace("\n", " ")
        lines.append(f"| {name} | **{status}** | {duration_text} | {rc_text} | {escaped_detail} |")

    if include_commands:
        command_rows = [(name, cmd) for name, _, _, _, _, cmd in mapped_rows if cmd]
        if command_rows:
            lines.extend(["", "<details>", "<summary>Executed commands</summary>", "", "```text"])
            for name, cmd in command_rows:
                lines.append(f"[{name}] {' '.join(cmd)}")
            lines.extend(["```", "</details>"])

    return "\n".join(lines) + "\n"


def _evaluate_exit_code(
    summary: Mapping[str, object],
    *,
    strict: bool,
    allow_blocked: bool,
) -> int:
    stages = _as_stages(summary.get("stages"))
    statuses = [map_stage_status(str(stage.get("status") or "not_run")) for stage in stages]
    if "Failed" in statuses:
        return 1
    if strict:
        raw_git = summary.get("git")
        if isinstance(raw_git, Mapping) and bool(raw_git.get("dirty")):
            return 1
        if not allow_blocked and ("Blocked" in statuses or not statuses):
            return 1
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--summary", required=True, type=Path, help="Input summary.yaml file.")
    parser.add_argument("--output", type=Path, default=None, help="Output Markdown path (default: stdout).")
    parser.add_argument("--title", default="Validation Evidence", help="Markdown section heading.")
    parser.add_argument("--no-commands", action="store_true", help="Omit executed commands block.")
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Return non-zero if tree is dirty or any stage is Failed/Blocked.",
    )
    parser.add_argument(
        "--allow-blocked",
        action="store_true",
        help="With --strict, permit Blocked stages (e.g., UE checks on Linux CI) while still failing on Failed/Dirty.",
    )
    args = parser.parse_args(argv)

    try:
        loaded = yaml.safe_load(args.summary.read_text(encoding="utf-8"))
        summary = _as_mapping(loaded, "root")
        markdown = render_pr_evidence_markdown(
            summary,
            title=args.title,
            include_commands=not args.no_commands,
        )
    except (OSError, ValueError, yaml.YAMLError) as exc:
        print(f"[FAIL] Cannot generate PR evidence: {exc}", file=sys.stderr)
        return 2

    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(markdown, encoding="utf-8")
    else:
        print(markdown, end="")
    return _evaluate_exit_code(summary, strict=args.strict, allow_blocked=args.allow_blocked)


if __name__ == "__main__":
    raise SystemExit(main())
