from __future__ import annotations

import subprocess
from pathlib import Path

import pytest

from scripts.build_tools import bake_height_fields


@pytest.fixture
def project(tmp_path: Path) -> Path:
    project_file = tmp_path / "Project.uproject"
    project_file.write_text("{}")
    content = tmp_path / "Content" / "Terrain"
    content.mkdir(parents=True)
    (content / "Map.umap").write_bytes(b"mock unreal package")
    (content / "Map.atlas").write_text("atlas-v1,/Game/Terrain/Map,1,1\n0,0,0,0,0\n")
    (content / "Ground.uasset").write_bytes(b"mock unreal package")
    return project_file


def test_preflight_rejects_lfs_pointer_before_ue(project: Path) -> None:
    ground = project.parent / "Content" / "Terrain" / "Ground.uasset"
    ground.write_bytes(b"version https://git-lfs.github.com/spec/v1\noid sha256:123\nsize 99\n")
    with pytest.raises(ValueError, match="Git LFS pointer"):
        bake_height_fields.run_bake(Path("missing-editor"), project, "/Game/Terrain/Map", atlas=True, verify_only=False)


def test_preflight_rejects_missing_atlas(project: Path) -> None:
    (project.parent / "Content" / "Terrain" / "Map.atlas").unlink()
    with pytest.raises(ValueError, match="Atlas sidecar"):
        bake_height_fields.preflight(project, "/Game/Terrain/Map", atlas=True)
    bake_height_fields.preflight(project, "/Game/Terrain/Map", atlas=False)


def test_bake_reopens_and_propagates_failures(project: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    commands: list[list[str]] = []
    results = iter([0, 3, 4, 0])

    def run(command: list[str], *, check: bool) -> subprocess.CompletedProcess[str]:
        assert not check
        commands.append(command)
        return subprocess.CompletedProcess(command, next(results))

    monkeypatch.setattr(subprocess, "run", run)
    args = (Path("editor"), project, "/Game/Terrain/Map")
    assert bake_height_fields.run_bake(*args, atlas=True, verify_only=False) == 3
    assert commands[0][-1] == "-atlas"
    assert commands[1] == [*commands[0], "-verifyonly"]
    assert bake_height_fields.run_bake(*args, atlas=True, verify_only=False) == 4
    assert len(commands) == 3
    assert bake_height_fields.run_bake(*args, atlas=False, verify_only=True) == 0
    assert commands[-1][-1] == "-verifyonly"
    assert "-atlas" not in commands[-1]


@pytest.mark.parametrize("package", ["/Game/../bad", "/Other/Map", "/Game/Map.Map"])
def test_preflight_rejects_invalid_package(project: Path, package: str) -> None:
    with pytest.raises(ValueError, match="long package name"):
        bake_height_fields.preflight(project, package, atlas=False)
