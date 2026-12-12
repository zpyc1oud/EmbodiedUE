"""Exercise the Windows opt-in without launching Unreal or touching any runner."""

from __future__ import annotations

import json
import os
import subprocess
from pathlib import Path
from typing import Any

import pytest
import yaml

from scripts.probes import run_verified_port_probe_ci as gate


def test_windows_probe_is_opt_in_without_free_form_input_or_public_log_upload() -> None:
    path = gate.ROOT / ".github/workflows/ue-windows-checks.yml"
    workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    job = workflow["jobs"]["ue-windows"]
    assert gate.HARNESS in workflow["on"]["pull_request"]["paths"]
    probe, upload = job["steps"][-2:]
    assert "run_verified_port_probe_ci.py" in probe["run"]
    assert "{{" not in probe["run"]
    assert "-cnotmatch '^validation/pr01-port-[0-9a-f]{40}$'" in probe["run"].split("uv run")[0]
    for term in (
        f"github.event.pull_request.base.sha == '{gate.BASE}'",
        "github.event.action == 'opened'",
        "github.event.pull_request.draft",
        "github.run_attempt == '1'",
        "github.actor == github.repository_owner",
        "github.triggering_actor == github.repository_owner",
        "github.event.pull_request.user.login == github.repository_owner",
        "startsWith(github.head_ref, 'validation/pr01-port-')",
    ):
        assert term in probe["if"] and term in job["timeout-minutes"]
    assert "&& 120 || 30" in job["timeout-minutes"]
    assert upload["if"] == "always() && !startsWith(github.head_ref, 'validation/pr01-port-')"


@pytest.fixture
def event(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> dict[str, Any]:
    branch = "validation/pr01-port-" + "a" * 40
    for key, value in {
        "EVENT_PATH": str(tmp_path / "event.json"),
        "EVENT_NAME": "pull_request",
        "RUN_ATTEMPT": "1",
        "ACTOR": gate.OWNER,
        "TRIGGERING_ACTOR": gate.OWNER,
        "REPOSITORY": gate.REPO,
        "REF": "refs/pull/123/merge",
        "HEAD_REF": branch,
        "BASE_REF": "main",
        "SHA": "b" * 40,
    }.items():
        monkeypatch.setenv("GITHUB_" + key, value)
    return {
        "action": "opened",
        "number": 123,
        "pull_request": {
            "draft": True,
            "user": {"login": gate.OWNER},
            "head": {"repo": {"full_name": gate.REPO}, "sha": "c" * 40, "ref": branch},
            "base": {"repo": {"full_name": gate.REPO}, "sha": gate.BASE, "ref": "main"},
        },
    }


@pytest.mark.parametrize(
    ("key", "value"),
    [
        ("GITHUB_ACTOR", "guest"),
        ("GITHUB_TRIGGERING_ACTOR", "guest"),
        ("GITHUB_RUN_ATTEMPT", "2"),
        ("GITHUB_EVENT_NAME", "pull_request_target"),
        ("GITHUB_REF", "refs/heads/main"),
        ("action", "synchronize"),
        ("pull_request.draft", False),
        ("pull_request.user.login", "guest"),
        ("pull_request.head.repo.full_name", "other/EmbodiedUE"),
        ("pull_request.base.sha", "0" * 40),
        ("pull_request.head.sha", "c" * 39),
        ("pull_request.head.ref", "ordinary-feature"),
        ("pull_request.head.ref", "validation/pr01-port-" + "A" * 40),
        ("pull_request.head.ref", "validation/pr01-port-" + "a" * 40 + "-extra"),
    ],
)
def test_rejects_other_requests(
    key: str, value: str | bool, event: dict[str, Any], monkeypatch: pytest.MonkeyPatch
) -> None:
    path = Path(os.environ["GITHUB_EVENT_PATH"])
    path.write_text(json.dumps(event), encoding="utf-8")
    assert gate.approved_revision() == ("b" * 40, "c" * 40, "a" * 40)
    if key.startswith("GITHUB_"):
        monkeypatch.setenv(key, str(value))
    else:
        target = event
        *parents, name = key.split(".")
        for parent in parents:
            target = target[parent]
        target[name] = value
        if key == "pull_request.head.ref":
            monkeypatch.setenv("GITHUB_HEAD_REF", str(value))
        path.write_text(json.dumps(event), encoding="utf-8")
    with pytest.raises(ValueError, match="Unapproved"):
        gate.approved_revision()


def test_local_clone_checks_both_commits_and_hydrates_lfs(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    if subprocess.run(["git", "lfs", "version"], capture_output=True).returncode:
        pytest.skip("Git LFS not installed")
    source = tmp_path / "source"
    source.mkdir()
    monkeypatch.setattr(gate, "ROOT", source)
    monkeypatch.setenv("GITHUB_TOKEN", "sentinel")
    assert "GITHUB_TOKEN" not in gate.child_environment()

    def git(*args: str) -> str:
        return gate.git(source, "-c", "user.name=Test", "-c", "user.email=test@example.org", *args)

    git("init", "-b", "main")
    git("lfs", "install", "--local", "--skip-repo")
    (source / ".gitattributes").write_text("*.bin filter=lfs diff=lfs merge=lfs -text\n")
    (source / "asset.bin").write_bytes(b"real content")
    git("add", ".")
    git("commit", "-qm", "base")
    monkeypatch.setattr(gate, "BASE", git("rev-parse", "HEAD"))
    git("switch", "-qc", "candidate")
    (source / "reviewed").write_text("reviewed tree")
    git("add", "reviewed")
    git("commit", "-qm", "head")
    head, tree = git("rev-parse", "HEAD"), git("rev-parse", "HEAD^{tree}")
    git("switch", "main")
    git("merge", "--no-ff", "-qm", "merge", head)
    git("switch", "--detach", "HEAD")
    merge = git("rev-parse", "HEAD")
    for revision in [("0" * 40, head, tree), (merge, gate.BASE, tree), (merge, head, "0" * 40)]:
        with pytest.raises(ValueError, match="Unexpected merge"):
            gate.checkout(tmp_path / "rejected", *revision)
    dest = tmp_path / "isolated"
    gate.checkout(dest, merge, head, tree)
    assert gate.git(dest, "rev-parse", "HEAD") == head != merge
    assert gate.git(dest, "remote") == ""
    assert (dest / "asset.bin").read_bytes() == b"real content"


def test_failure_is_private_and_scratch_is_scoped(
    event: dict[str, Any], tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    Path(os.environ["GITHUB_EVENT_PATH"]).write_text(json.dumps(event), encoding="utf-8")
    monkeypatch.setenv("RUNNER_TEMP", str(tmp_path))

    def fail(dest: Path, *_: str) -> None:
        dest.mkdir()
        (dest / "trace").write_text("private")
        raise OSError(f"private {dest}")

    monkeypatch.setattr(gate, "checkout", fail)
    assert gate.main() == 1
    assert capsys.readouterr().out == "Gate A failed at checkout\n"
    assert list(tmp_path.iterdir()) == [tmp_path / "event.json"]


@pytest.fixture
def summary_data(tmp_path: Path) -> dict[str, Any]:
    head = "c" * 40
    rows: list[dict[str, Any]] = []
    data = {
        "sha": head,
        "engine": "5.8",
        "test": "UERL.Unit.Policy.PortProbe",
        "consumer": "UERLEngine-only",
        "status": "PASS",
        "runs": ["editor", "editor-alloc", "game", "game-alloc"],
        "layouts": ["legacy", "packed", "stateless", "split"],
        "frames": 64,
        "passes": ["replay", "feedback"],
        "allocation_review": "pending",
        "timings": rows,
    }
    evidence = tmp_path / ".scratch/port-probe" / ("b" * 32)
    evidence.mkdir(parents=True)
    for name in ("build-editor.log", "build-cook-stage.log", "editor-alloc.utrace", "game-alloc.utrace"):
        (evidence / name).write_text("private")
    for run in gate.RUNS:
        ctx = "Editor" if run.startswith("editor") else "CookedGame"
        asset = "" if run == "editor" else evidence.name
        prefix = "[2026.12.12-15.45.00:123][  2]LogTemp: Display: UERLPortProbe"
        lines = []
        for i, layout in enumerate(("legacy", "packed", "stateless", "split")):
            for mode in ("replay", "feedback"):
                lines.append(f"{prefix} {layout} {mode} n=64 max_abs action=0 targets=0 state=0")
            build = i + 10 * gate.RUNS.index(run)
            lines.append(
                f"{prefix} {layout} build_ms={build}.000 acquire_ms=0.125 first/p50/p95_us "
                "pack=0.001/0.000/0.001 infer=1.000/0.100/2.000 apply_sink=0.000/0.001/0.001"
            )
            if run in ("editor", "game"):
                rows.append(
                    {
                        "run": run,
                        "layout": layout,
                        "build_ms": build,
                        "acquire_ms": 0.125,
                        "pack_us": [0.001, 0, 0.001],
                        "infer_us": [1, 0.1, 2],
                        "apply_sink_us": [0, 0.001, 0.001],
                    }
                )
        lines.append(f"{prefix} PASS context={ctx} id={asset} runtime=NNERuntimeORTCpu")
        lines.append("LogAutomationController: Display: " + lines[-1])
        (evidence / f"{run}.log").write_text("\n".join(lines))
    return data


def test_only_complete_sanitized_results_pass(tmp_path: Path, summary_data: dict[str, Any]) -> None:
    head = "c" * 40
    summary = tmp_path / "summary.json"
    data = summary_data
    evidence = tmp_path / ".scratch/port-probe" / ("b" * 32)
    summary.write_text(json.dumps(data))
    assert json.loads(gate.verify_result(tmp_path, head, summary)) == data
    summary.write_text('{"sha":"bad",' + json.dumps(data)[1:])
    with pytest.raises(ValueError, match="Duplicate"):
        gate.verify_result(tmp_path, head, summary)
    summary.write_text(json.dumps(data))
    with pytest.raises(ValueError, match="Invalid summary"):
        gate.verify_result(tmp_path, "a" * 40, summary)
    (evidence / "game-alloc.utrace").write_bytes(b"")
    with pytest.raises(ValueError, match="Missing evidence"):
        gate.verify_result(tmp_path, head, summary)
    (evidence / "game-alloc.utrace").write_bytes(b"trace")
    (evidence / "game.log").write_text("[redacted]")
    with pytest.raises(ValueError, match="Missing run"):
        gate.verify_result(tmp_path, head, summary)
    summary.write_text(json.dumps(data | {"path": "private"}))
    with pytest.raises(ValueError, match="Invalid summary"):
        gate.verify_result(tmp_path, head, summary)


@pytest.mark.parametrize(
    ("field", "bad"),
    [
        ("run", "editor-alloc"),
        ("layout", "split"),
        ("path", "private"),
        ("acquire_ms", False),
        ("acquire_ms", "0.125"),
        ("acquire_ms", 360_001),
        ("build_ms", float("nan")),
        ("build_ms", -1),
        ("build_ms", 0.0001),
        ("pack_us", [0.001, False, 0.001]),
        ("pack_us", [1, 2]),
        ("infer_us", [1, 2, 1]),
        ("infer_us", [float("inf"), 1, 2]),
        ("apply_sink_us", [0, 1, 360_000_001]),
        ("apply_sink_us", [0, 1, 1, 2]),
    ],
)
def test_rejects_malformed_or_unverified_timings(
    tmp_path: Path, summary_data: dict[str, Any], field: str, bad: object
) -> None:
    summary_data["timings"][0][field] = bad
    summary = tmp_path / "summary.json"
    summary.write_text(json.dumps(summary_data))
    with pytest.raises(ValueError, match=r"timing|Timing|percentile|first/p50"):
        gate.verify_result(tmp_path, "c" * 40, summary)


def test_no_duplicate_reordered_or_invented_values(tmp_path: Path, summary_data: dict[str, Any]) -> None:
    summary = tmp_path / "summary.json"
    rows = summary_data["timings"]
    for wrong in (rows[:-1], [rows[0]] * 8, rows[::-1], [rows[0] | {"acquire_ms": 0.5}, *rows[1:]]):
        summary.write_text(json.dumps(summary_data | {"timings": wrong}))
        with pytest.raises(ValueError, match=r"Invalid summary|Wrong timing|Timing differs"):
            gate.verify_result(tmp_path, "c" * 40, summary)
    raw = json.dumps(summary_data)
    for forged in (
        raw.replace('"run":', '"run":"unknown","run":', 1),
        raw.replace('"build_ms": 0,', '"build_ms": 1e-999,', 1),
    ):
        assert forged != raw
        summary.write_text(forged)
        with pytest.raises(ValueError, match=r"Duplicate|representable"):
            gate.verify_result(tmp_path, "c" * 40, summary)
