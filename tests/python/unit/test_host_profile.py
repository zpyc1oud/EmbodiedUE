from __future__ import annotations

import json
import tempfile
from pathlib import Path

import pytest

import kinegen
from kinegen.errors import ConfigError
from kinegen.host import detect_ue_root, init_host_profile, resolve_host_profile
from kinegen.host import profile as host_profile_module


def _create_fake_ue_root(root: Path) -> Path:
    exe = root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
    build_bat = root / "Engine/Build/BatchFiles/Build.bat"
    exe.parent.mkdir(parents=True, exist_ok=True)
    build_bat.parent.mkdir(parents=True, exist_ok=True)
    exe.write_bytes(b"fake-ue-cmd")
    build_bat.write_text("@echo off\n", encoding="utf-8")
    return root


def _create_complete_host_tree(root: Path) -> tuple[Path, Path]:
    ue_root = _create_fake_ue_root(root / "UE_5.8")
    entry = ue_root / "Engine/Content/Maps/Entry.umap"
    entry.parent.mkdir(parents=True, exist_ok=True)
    entry.write_bytes(b"map")
    for rel in (
        "Engine/Plugins/Runtime/ProceduralMeshComponent/ProceduralMeshComponent.uplugin",
        "Engine/Plugins/Experimental/NNERuntimeORT/NNERuntimeORT.uplugin",
    ):
        plugin = ue_root / rel
        plugin.parent.mkdir(parents=True, exist_ok=True)
        plugin.write_text('{"FileVersion": 3}', encoding="utf-8")

    project_dir = root / "repo/engine"
    for rel in (
        "Binaries/Win64/UnrealEditor-UERLHost.dll",
        "Plugins/UERLTraining/Binaries/Win64/UnrealEditor-UERLWorker.dll",
    ):
        binary = project_dir / rel
        binary.parent.mkdir(parents=True, exist_ok=True)
        binary.write_bytes(b"dll")
    for rel in (
        "Plugins/UERLEngine/UERLEngine.uplugin",
        "Plugins/UERLTraining/UERLTraining.uplugin",
    ):
        plugin = project_dir / rel
        plugin.parent.mkdir(parents=True, exist_ok=True)
        plugin.write_text('{"FileVersion": 3}', encoding="utf-8")
    project = project_dir / "UERLHost.uproject"
    project.write_text(
        json.dumps(
            {
                "Plugins": [
                    {"Name": name, "Enabled": True}
                    for name in ("UERLEngine", "UERLTraining", "ProceduralMeshComponent", "NNERuntimeORT")
                ]
            }
        ),
        encoding="utf-8",
    )
    return ue_root, project


def test_config_paths_are_relative_and_explicit_values_win(tmp_path: Path) -> None:
    config = tmp_path / ".kinegen.toml"
    config.write_text("ue_root = 'UE_5.8'\nproject = 'host/UERLHost.uproject'\n", encoding="utf-8")
    selected = resolve_host_profile(config_path=config, project=Path("explicit.uproject"))
    assert selected.ue_root == (tmp_path / "UE_5.8").resolve()
    assert selected.ue_executable == (tmp_path / "UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    assert selected.build_bat == (tmp_path / "UE_5.8/Engine/Build/BatchFiles/Build.bat").resolve()
    assert selected.project == Path("explicit.uproject").resolve()
    assert selected.sources == {"ue_root": "config", "ue_executable": "derived", "project": "explicit"}


def test_missing_config_raises_host_config_missing(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    missing = tmp_path / ".kinegen.toml"
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", missing)
    with pytest.raises(ConfigError) as error:
        resolve_host_profile()
    assert error.value.code == "HOST_CONFIG_MISSING"
    assert "init" in str(error.value)


@pytest.mark.parametrize(
    "content",
    [
        "broken = [",
        "ue_root = 'UE'",
        "project = 'host.uproject'",
        "ue_root = 2\nproject = 'x'",
        "ue_root = ''\nproject = 'x'",
        "ue_root = 'UE'\nproject = 'x'\nue_executable = 'old.exe'",
        "typo = 'x'\nue_root = 'UE'\nproject = 'x'",
    ],
)
def test_invalid_configs_fail_even_with_explicit_overrides(tmp_path: Path, content: str) -> None:
    config = tmp_path / ".kinegen.toml"
    config.write_text(content, encoding="utf-8")
    partial = content in {"ue_root = 'UE'", "project = 'host.uproject'"}
    override = None if partial else tmp_path / "override.uproject"
    with pytest.raises(ConfigError) as error:
        resolve_host_profile(config_path=config, project=override)
    assert error.value.code == "INVALID_HOST_PROFILE"


def test_explicit_ue_executable_and_project_skip_config_file(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", tmp_path / "absent.toml")
    exe = tmp_path / "UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
    proj = tmp_path / "repo/engine/UERLHost.uproject"
    selected = resolve_host_profile(ue_executable=exe, project=proj)
    assert selected.ue_root == (tmp_path / "UE_5.8").resolve()
    assert selected.ue_executable == exe.resolve()
    assert selected.project == proj.resolve()
    assert selected.sources == {"ue_root": "inferred", "ue_executable": "explicit", "project": "explicit"}


def test_detect_ue_root_prefers_launcher_manifest_then_candidates(tmp_path: Path) -> None:
    launcher_root = _create_fake_ue_root(tmp_path / "EpicLauncher/UE_5.8")
    fallback_root = _create_fake_ue_root(tmp_path / "Fallback/UE_5.8")
    manifest = tmp_path / "LauncherInstalled.dat"
    manifest.write_text(
        json.dumps(
            {
                "InstallationList": [
                    {"AppName": "UE_5.7", "InstallLocation": str(tmp_path / "UE_5.7")},
                    {"AppName": "UE_5.8", "InstallLocation": str(launcher_root)},
                ]
            }
        ),
        encoding="utf-8",
    )
    assert detect_ue_root(launcher_manifest=manifest, candidates=(fallback_root,)) == launcher_root.resolve()
    manifest.write_text("{broken", encoding="utf-8")
    assert detect_ue_root(launcher_manifest=manifest, candidates=(fallback_root,)) == fallback_root.resolve()


def test_init_validates_writes_repo_config_and_allows_prebuild_bootstrap(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    ue_root, project = _create_complete_host_tree(tmp_path)
    config = tmp_path / "repo/.kinegen.toml"
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config)
    monkeypatch.setattr(host_profile_module, "detect_ue_root", lambda: ue_root)

    profile = kinegen.init()
    assert profile.config_path == config.resolve()
    assert profile.ue_root == ue_root.resolve()
    assert profile.project == project.resolve()
    assert config.is_file()

    resolved = resolve_host_profile()
    assert resolved.ue_root == ue_root.resolve()
    assert resolved.ue_executable == (ue_root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    assert resolved.project == project.resolve()

    (project.parent / "Binaries/Win64/UnrealEditor-UERLHost.dll").unlink()
    config.unlink()
    prebuild = init_host_profile()
    assert prebuild.config_path.is_file()


def test_init_does_not_write_when_validation_fails(tmp_path: Path) -> None:
    ue_root, project = _create_complete_host_tree(tmp_path)
    (ue_root / "Engine/Plugins/Experimental/NNERuntimeORT/NNERuntimeORT.uplugin").unlink()
    config = tmp_path / "repo/.kinegen.toml"
    with pytest.raises(ConfigError, match="Host validation failed"):
        init_host_profile(ue_root=ue_root, project=project, config_path=config)
    assert not config.exists()


def test_default_config_path_falls_back_to_cwd_when_outside_repo(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    with tempfile.TemporaryDirectory() as raw_dir:
        outside = Path(raw_dir)
        anchor = outside / "site-packages/kinegen/host/profile.py"
        anchor.parent.mkdir(parents=True)
        anchor.write_text("", encoding="utf-8")
        with monkeypatch.context() as scoped:
            scoped.chdir(outside)
            assert host_profile_module._default_config_path(anchor) == (outside / ".kinegen.toml").resolve()
