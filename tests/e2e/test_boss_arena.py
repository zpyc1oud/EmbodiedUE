"""Build and exercise the native test in the standalone BossArena project."""

from __future__ import annotations

import os
import shutil
from pathlib import Path

import pytest

from demos.BossArena.setup_plugins import sync_plugins
from scripts.test_runner_support import TestRun
from tests.e2e.support.host import resolve_test_host

DEMO = Path(__file__).resolve().parents[2] / "demos/BossArena"
BOSS_CASE = "BossArena.Integration.BossDemo.ChaseAndBallisticImpact"
pytestmark = pytest.mark.heavy_memory


def test_boss_arena_native_automation(tmp_path: Path) -> None:
    executable = resolve_test_host().ue_executable
    build = executable.parents[2] / "Build/BatchFiles/Build.bat"
    assert build.is_file(), f"BossArenaEditor build script is missing: {build}"

    project_root = tmp_path / "BossArena"
    for directory in ("Config", "Content", "Source"):
        shutil.copytree(DEMO / directory, project_root / directory)
    project = project_root / "BossArena.uproject"
    shutil.copy2(DEMO / project.name, project)
    sync_plugins(project_root=project_root)

    output_root = Path(os.environ.get("UERL_TEST_OUTPUT_DIR", str(tmp_path)))
    run = TestRun(output_root, ["BossArenaEditor build", "BossArena Automation"], 1200)
    assert (
        run.run(
            0,
            [
                str(build),
                "BossArenaEditor",
                "Win64",
                "Development",
                f"-Project={project}",
                "-WaitMutex",
                "-MaxParallelActions=2",
                "-DisableAdaptiveUnity",
                "-NoUBA",
            ],
        )
        == 0
    )

    log = run.directory / "BossArena.ue.log"
    run.set_stage_progress(1, total=1, log_path=log, kind="automation")
    assert (
        run.run(
            1,
            [
                str(executable),
                str(project),
                "/Engine/Maps/Entry",
                f"-ExecCmds=Automation RunTests {BOSS_CASE};Quit",
                f"-abslog={log}",
                "-DisablePlugins=PythonScriptPlugin",
                "-unattended",
                "-nullrhi",
                "-nosound",
                "-NoSplash",
                "-notraceserver",
                "-trace=none",
                "-traceautostart=false",
            ],
        )
        == 0
    )
    assert run.check_automation(1, log, 1, required_names=(BOSS_CASE,)) == 0
