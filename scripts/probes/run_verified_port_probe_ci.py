"""Run the reviewed PR01 tree once, without publishing the probe's private workspace."""

from __future__ import annotations

import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OWNER = "zpyc1oud"
REPO = f"{OWNER}/EmbodiedUE"
BASE = "4f10215e9f458c3f23b3b962809c0e46805d76cf"
HARNESS = "scripts/probes/run_uerl_port_probe.ps1"
RUNS = ["editor", "editor-alloc", "game", "game-alloc"]


def approved_revision() -> tuple[str, str, str]:
    """The owner supplies the approved tree in the branch name, not in executable input."""
    env = os.environ
    event = json.loads(Path(env["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    pr = event["pull_request"]
    head, base = pr["head"], pr["base"]
    branch = re.fullmatch("validation/pr01-port-([0-9a-f]{40})", head["ref"])
    merge = env["GITHUB_SHA"]
    if not (
        branch
        and env["GITHUB_EVENT_NAME"] == "pull_request"
        and event["action"] == "opened"
        and pr["draft"] is True
        and env["GITHUB_RUN_ATTEMPT"] == "1"
        and env["GITHUB_ACTOR"] == env["GITHUB_TRIGGERING_ACTOR"] == pr["user"]["login"] == OWNER
        and env["GITHUB_REPOSITORY"] == head["repo"]["full_name"] == base["repo"]["full_name"] == REPO
        and env["GITHUB_REF"] == f"refs/pull/{event['number']}/merge"
        and env["GITHUB_HEAD_REF"] == head["ref"]
        and env["GITHUB_BASE_REF"] == base["ref"] == "main"
        and base["sha"] == BASE
        and re.fullmatch("[0-9a-f]{40}", head["sha"])
        and re.fullmatch("[0-9a-f]{40}", merge)
    ):
        raise ValueError("Unapproved pull request")
    return merge, head["sha"], branch[1]


def child_environment() -> dict[str, str]:
    # Keep the Windows toolchain, not Actions tokens, workflow command files or Git credentials.
    allowed = [
        "SYSTEMROOT",
        "SYSTEMDRIVE",
        "WINDIR",
        "COMSPEC",
        "PATH",
        "PATHEXT",
        "TEMP",
        "TMP",
        "USERPROFILE",
        "HOMEDRIVE",
        "HOMEPATH",
        "USERNAME",
        "COMPUTERNAME",
        "APPDATA",
        "LOCALAPPDATA",
        "PROGRAMDATA",
        "PROGRAMFILES",
        "PROGRAMFILES(X86)",
        "PROGRAMW6432",
        "COMMONPROGRAMFILES",
        "COMMONPROGRAMFILES(X86)",
        "COMMONPROGRAMW6432",
        "PUBLIC",
        "NUMBER_OF_PROCESSORS",
        "PROCESSOR_ARCHITECTURE",
        "PSMODULEPATH",
        "UE_ROOT",
        "UE_SDKS_ROOT",
        "DOTNET_ROOT",
        "RUNNER_TRACKING_ID",  # Preserve runner cleanup on cancellation, not its auth environment.
    ]
    return {k: v for k, v in os.environ.items() if k.upper() in allowed} | {
        "GIT_TERMINAL_PROMPT": "0",
        "GIT_ALLOW_PROTOCOL": "file",
        "GIT_CONFIG_GLOBAL": os.devnull,
        "GIT_CONFIG_NOSYSTEM": "1",
        "POWERSHELL_TELEMETRY_OPTOUT": "1",
        "DOTNET_CLI_TELEMETRY_OPTOUT": "1",
    }


def git(cwd: Path, *args: str) -> str:
    return subprocess.run(
        ["git", *args],
        cwd=cwd,
        env=child_environment(),
        stdin=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        check=True,
        timeout=180,
        encoding="utf-8",
    ).stdout.strip()


def checkout(dest: Path, merge: str, head: str, tree: str) -> None:
    # The ordinary job tests GitHub's merge. A changed base must never silently change the probe.
    if git(ROOT, "show", "-s", "--format=%H %P %T", "HEAD") != f"{merge} {BASE} {head} {tree}":
        raise ValueError("Unexpected merge, parents or tree")
    if git(ROOT, "rev-parse", f"{head}^{{tree}}") != tree:
        raise ValueError("Unreviewed head")
    git(ROOT, "diff", "--quiet", "HEAD", "--", "scripts/probes", ".github/workflows/ue-windows-checks.yml")
    git(ROOT, "clone", "--local", "--no-hardlinks", "--no-checkout", "--quiet", str(ROOT), str(dest))
    git(dest, "remote", "remove", "origin")
    git(dest, "lfs", "install", "--local", "--skip-repo")
    # actions/checkout already hydrated this exact tree. No remote access or second credential.
    storage = (ROOT / ".git/lfs").as_posix()
    git(dest, "-c", f"lfs.storage={storage}", "checkout", "--quiet", "--detach", head)
    if git(dest, "show", "-s", "--format=%H %T", "HEAD") != f"{head} {tree}" or git(dest, "status", "--porcelain"):
        raise ValueError("Unclean or mismatched probe checkout")


def invoke(dest: Path, head: str, summary: Path) -> None:
    command = ["pwsh", "-NoProfile", "-File", HARNESS, "-ExpectedSha", head, "-SummaryPath", str(summary)]
    process = subprocess.Popen(
        command,
        cwd=dest,
        env=child_environment(),
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        if process.wait(timeout=75 * 60) != 0:
            raise RuntimeError("Port probe failed")
    finally:
        if process.poll() is None:
            try:
                subprocess.run(
                    ["taskkill.exe", "/T", "/F", "/PID", str(process.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=15,
                    check=True,
                )
            finally:
                if process.poll() is None:
                    process.kill()
                process.wait(timeout=10)


def _unique(items: list[tuple[str, object]]) -> dict[str, object]:
    result = dict(items)
    if len(items) != len(result):
        raise ValueError("Duplicate summary key")
    return result


def verify_result(dest: Path, head: str, summary: Path) -> str:
    # The harness checks all per-frame markers and writes the summary only after all four runs.
    expected = {
        "sha": head,
        "engine": "5.8",
        "test": "UERL.Unit.Policy.PortProbe",
        "consumer": "UERLEngine-only",
        "status": "PASS",
        "runs": RUNS,
        "layouts": ["legacy", "packed", "stateless", "split"],
        "frames": 64,
        "passes": ["replay", "feedback"],
        "allocation_review": "pending",
    }
    safe = json.dumps(expected, sort_keys=True)
    data = json.loads(summary.read_text(encoding="utf-8-sig"), object_pairs_hook=_unique)
    if json.dumps(data, sort_keys=True) != safe:
        raise ValueError("Invalid summary")
    (evidence,) = (dest / ".scratch/port-probe").iterdir()
    if not re.fullmatch("[0-9a-f]{32}", evidence.name):
        raise ValueError("Invalid evidence directory")
    for name in ("build-editor.log", "build-cook-stage.log", "editor-alloc.utrace", "game-alloc.utrace"):
        if not (evidence / name).is_file() or not (evidence / name).stat().st_size:
            raise ValueError("Missing evidence")
    for run in RUNS:
        context = "Editor" if run.startswith("editor") else "CookedGame"
        asset = "" if run == "editor" else evidence.name
        marker = f"UERLPortProbe PASS context={context} id={asset} runtime=NNERuntimeORTCpu"
        raw = (evidence / f"{run}.log").read_bytes()
        text = raw.decode("utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig")
        if text.count("UERLPortProbe PASS ") != 1 or not re.search(re.escape(marker) + r"\s*$", text, re.MULTILINE):
            raise ValueError("Missing run marker")
    return safe  # Never echo data from the summary or logs.


def main() -> int:
    stage = "approval"
    try:
        merge, head, tree = approved_revision()
        stage = "checkout"
        with tempfile.TemporaryDirectory(prefix="ga", dir=os.environ["RUNNER_TEMP"]) as scratch:
            dest, summary = Path(scratch) / "c", Path(scratch) / "summary.json"
            checkout(dest, merge, head, tree)
            stage = "probe"
            invoke(dest, head, summary)
            stage = "evidence"
            safe = verify_result(dest, head, summary)
            stage = "cleanup"
    except Exception:
        # Even exception text can contain absolute host paths or untrusted process output.
        print(f"Gate A failed at {stage}")
        return 1
    print(f"Gate A merge={merge} tree={tree} {safe}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
