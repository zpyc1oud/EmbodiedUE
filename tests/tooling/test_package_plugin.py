"""Dry-run the UERLEngine BuildPlugin command."""

from __future__ import annotations

import importlib.util
import subprocess
import sys
from pathlib import Path
from types import ModuleType

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "package_plugin.py"


def _load() -> ModuleType:
    spec = importlib.util.spec_from_file_location("package_plugin", SCRIPT)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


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
            str(SCRIPT),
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

    module = _load()
    command = module.build_uat_command(engine_root=engine, repo_root=repo, output=output)
    assert command[0] == str(uat)
    assert command[1] == "BuildPlugin"
    assert command[-1] == "-TargetPlatforms=Win64"


def test_create_plugin_zip_omits_intermediate_and_prefixes_plugin_name(tmp_path: Path) -> None:
    import zipfile

    module = _load()
    pkg = tmp_path / "built"
    (pkg / "Binaries" / "Win64").mkdir(parents=True)
    (pkg / "Intermediate" / "Build").mkdir(parents=True)
    (pkg / "Saved" / "Logs").mkdir(parents=True)
    (pkg / "UERLEngine.uplugin").write_text('{"Installed": true}\n', encoding="utf-8")
    (pkg / "Binaries" / "Win64" / "UnrealEditor-UERLPolicy.dll").write_bytes(b"dll")
    (pkg / "Intermediate" / "Build" / "temp.obj").write_bytes(b"obj")
    (pkg / "Saved" / "Logs" / "build.log").write_text("log", encoding="utf-8")

    zip_path = module.create_plugin_zip(package_dir=pkg, zip_path=tmp_path / "UERLEngine-UE5.8-Win64.zip")
    with zipfile.ZipFile(zip_path) as archive:
        names = set(archive.namelist())
    assert "UERLEngine/UERLEngine.uplugin" in names
    assert "UERLEngine/Binaries/Win64/UnrealEditor-UERLPolicy.dll" in names
    assert not any("Intermediate" in name or "Saved" in name for name in names)


def test_deployment_doc_extract_path_matches_zip_prefix() -> None:
    doc = (Path(__file__).resolve().parents[2] / "docs" / "deployment.md").read_text(encoding="utf-8")
    assert "Extract `UERLEngine.zip` into `<YourUE58Project>/Plugins/`" in doc
    assert "Extract `UERLEngine.zip` into `<YourUE58Project>/Plugins/UERLEngine/`" not in doc


def test_quickstart_map_and_robot_assets_exist_in_plugin_content() -> None:
    content = SCRIPT.parents[1] / "engine/Plugins/UERLEngine/Content"
    assert (content / "Maps/L_UERLQuickStart.umap").is_file()
    robot = content / "Samples/PhantomX"
    for asset in ("DA_PhantomX_FlatWalk", "PA_PhantomX", "SK_PhantomX", "SK_PhantomX_Skeleton"):
        assert (robot / f"{asset}.uasset").is_file()
