"""Dry-run the UERLEngine BuildPlugin command."""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

from scripts.build_tools import package_plugin

DEV = Path(__file__).resolve().parents[2] / "scripts/dev.py"


def test_dry_run_prints_uat_command_without_running_it(tmp_path: Path) -> None:
    repo = tmp_path / "repo"
    plugin = repo / "engine" / "Plugins" / "UERLEngine"
    plugin.mkdir(parents=True)
    (plugin / "UERLEngine.uplugin").write_text("{}\n", encoding="utf-8")
    engine = tmp_path / "UE_5.8"
    uat = engine / "Engine" / "Build" / "BatchFiles" / "RunUAT.bat"
    uat.parent.mkdir(parents=True)
    uat.write_text("@echo should-not-run\n", encoding="utf-8")
    output = tmp_path / "dist" / "UERLEngine"

    completed = subprocess.run(
        [
            sys.executable,
            str(DEV),
            "build",
            "plugin",
            "--engine",
            str(engine),
            "--repo-root",
            str(repo),
            "--output",
            str(output),
            "--dry-run",
        ],
        check=False,
        capture_output=True,
        text=True,
        timeout=30,
    )

    assert completed.returncode == 0
    assert "should-not-run" not in completed.stdout
    assert str(uat) in completed.stdout
    assert "BuildPlugin" in completed.stdout
    assert str(plugin / "UERLEngine.uplugin") in completed.stdout
    assert str(output.resolve()) in completed.stdout
    assert "Win64" in completed.stdout

    command = package_plugin.build_uat_command(engine_root=engine, repo_root=repo, output=output)
    assert command[0] == str(uat)
    assert command[1] == "BuildPlugin"
    assert command[-1] == "-TargetPlatforms=Win64"


def test_plugin_build_requires_a_successful_boundary_check(tmp_path: Path) -> None:
    def build() -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                str(DEV),
                "build",
                "plugin",
                "--repo-root",
                str(tmp_path),
                "--engine",
                str(tmp_path),
                "--output",
                str(tmp_path / "dist"),
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )

    checker = tmp_path / "scripts/checks/check_arch_boundaries.py"
    missing = build()
    assert missing.returncode == 1
    assert checker.name in missing.stderr
    assert "RunUAT.bat not found" not in missing.stderr

    checker.parent.mkdir(parents=True)
    shutil.copyfile(DEV.parent / "checks" / checker.name, checker)
    missing_entry = build()
    assert missing_entry.returncode == 1
    assert "dev.py" in missing_entry.stderr
    assert "RunUAT.bat not found" not in missing_entry.stderr

    shutil.copyfile(DEV, tmp_path / "scripts/dev.py")
    rejected = build()
    assert rejected.returncode == 1
    assert "UE_PLUGIN_SPLIT" in rejected.stdout
    assert "Plugin boundary check failed" in rejected.stderr
    assert "RunUAT.bat not found" not in rejected.stderr

    descriptor = tmp_path / "engine/Plugins/UERLEngine/UERLEngine.uplugin"
    descriptor.parent.mkdir(parents=True)
    descriptor.write_text('{"Plugins": [{"Name": "NNERuntimeORT", "Enabled": true}]}', encoding="utf-8")
    accepted = build()
    assert accepted.returncode == 1
    assert "RunUAT.bat not found" in accepted.stderr
    assert "Plugin boundary check failed" not in accepted.stderr


def test_create_plugin_zip_omits_intermediate_and_prefixes_plugin_name(tmp_path: Path) -> None:
    import zipfile

    pkg = tmp_path / "built"
    (pkg / "Binaries" / "Win64").mkdir(parents=True)
    (pkg / "Intermediate" / "Build").mkdir(parents=True)
    (pkg / "Saved" / "Logs").mkdir(parents=True)
    (pkg / "UERLEngine.uplugin").write_text('{"Installed": true}\n', encoding="utf-8")
    (pkg / "Binaries" / "Win64" / "UnrealEditor-UERLPolicy.dll").write_bytes(b"dll")
    (pkg / "Intermediate" / "Build" / "temp.obj").write_bytes(b"obj")
    (pkg / "Saved" / "Logs" / "build.log").write_text("log", encoding="utf-8")

    zip_path = package_plugin.create_plugin_zip(package_dir=pkg, zip_path=tmp_path / "UERLEngine-UE5.8-Win64.zip")
    with zipfile.ZipFile(zip_path) as archive:
        names = set(archive.namelist())
    assert "UERLEngine/UERLEngine.uplugin" in names
    assert "UERLEngine/Binaries/Win64/UnrealEditor-UERLPolicy.dll" in names
    assert not any("Intermediate" in name or "Saved" in name for name in names)


def test_quickstart_map_and_robot_assets_exist_in_plugin_content() -> None:
    content = DEV.parents[1] / "engine/Plugins/UERLEngine/Content"
    assert (content / "Maps/L_UERLQuickStart.umap").is_file()
    robot = content / "Samples/PhantomX"
    for asset in ("DA_PhantomX_FlatWalk", "PA_PhantomX", "SK_PhantomX", "SK_PhantomX_Skeleton"):
        assert (robot / f"{asset}.uasset").is_file()
