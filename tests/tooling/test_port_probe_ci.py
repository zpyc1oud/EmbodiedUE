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
    for term in (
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


def test_only_complete_sanitized_results_pass(tmp_path: Path) -> None:
    head = "c" * 40
    summary = tmp_path / "summary.json"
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
    }
    summary.write_text(json.dumps(data))
    evidence = tmp_path / ".scratch/port-probe" / ("b" * 32)
    evidence.mkdir(parents=True)
    for name in ("build-editor.log", "build-cook-stage.log", "editor-alloc.utrace", "game-alloc.utrace"):
        (evidence / name).write_text("private")
    for run in gate.RUNS:
        ctx = "Editor" if run.startswith("editor") else "CookedGame"
        asset = "" if run == "editor" else evidence.name
        (evidence / f"{run}.log").write_text(f"UERLPortProbe PASS context={ctx} id={asset} runtime=NNERuntimeORTCpu")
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
