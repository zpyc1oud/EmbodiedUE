from __future__ import annotations

import json
import shutil
import stat
from pathlib import Path
from types import ModuleType, SimpleNamespace

import pytest

from kinegen.application import project_installer
from kinegen.cli import deploy

REPO_ROOT = Path(__file__).resolve().parents[2]


def _load() -> ModuleType:
    return project_installer


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _layout(root: Path) -> tuple[Path, Path]:
    repo = root / "repo"
    plugin = repo / "engine" / "Plugins" / "UERLEngine"
    _write(plugin / "UERLEngine.uplugin", '{"FileVersion": 3, "VersionName": "1.0.0"}\n')
    _write(plugin / "Binaries" / "Win64" / "skip.dll", "bin")
    robot = repo / "engine" / "Content" / "Robots" / "PhantomX"
    for name in ("SK_PhantomX.uasset", "SK_PhantomX_Skeleton.uasset", "PA_PhantomX.uasset"):
        _write(robot / name, name)
    game = root / "game"
    _write(game / "CleanGame.uproject", json.dumps({"FileVersion": 3, "EngineAssociation": "5.8"}) + "\n")
    return repo, game


def test_default_install_is_non_invasive_and_leaves_ini_and_source_untouched(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)

    reports = install.install(project_dir=game, repo_root=repo)

    data = json.loads((game / "CleanGame.uproject").read_text(encoding="utf-8"))
    enabled = {entry["Name"]: entry["Enabled"] for entry in data["Plugins"]}
    assert enabled == {"UERLEngine": True, "NNERuntimeORT": True}
    assert "Modules" not in data
    assert (game / "Plugins" / "UERLEngine" / "UERLEngine.uplugin").is_file()
    assert not (game / "Plugins" / "UERLEngine" / "Binaries").exists()
    assert not (game / "Content" / "Robots" / "PhantomX").exists()
    assert not (game / "Config" / "DefaultEngine.ini").exists()
    assert not (game / "Source").exists()
    assert "demo: none" in reports
    assert any("DefaultEngine.ini and Source/ left untouched" in line for line in reports)
    assert any("[ADVISORY] physics:" in line for line in reports)
    assert any("[ADVISORY] packaging:" in line for line in reports)


def test_demo_phantomx_installs_demo_assets_without_mutating_ini_or_modules(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)

    install.install(project_dir=game, repo_root=repo, demo="phantomx")

    for name in ("SK_PhantomX.uasset", "SK_PhantomX_Skeleton.uasset", "PA_PhantomX.uasset"):
        assert (game / "Content" / "Robots" / "PhantomX" / name).is_file()
    assert not (game / "Config" / "DefaultEngine.ini").exists()
    assert not (game / "Source").exists()


def test_existing_assets_and_stricter_physics_are_preserved_unless_forced(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)
    install.install(project_dir=game, repo_root=repo, demo="phantomx")

    marker = game / "Plugins" / "UERLEngine" / "keep.txt"
    marker.write_text("keep", encoding="utf-8")
    mesh = game / "Content" / "Robots" / "PhantomX" / "SK_PhantomX.uasset"
    mesh.write_text("original-mesh", encoding="utf-8")
    (game / "Config" / "DefaultEngine.ini").parent.mkdir(parents=True, exist_ok=True)
    (game / "Config" / "DefaultEngine.ini").write_text(
        "[/Script/Engine.PhysicsSettings]\n"
        "bTickPhysicsAsync=True\n"
        "bSubstepping=False\n"
        "bSubsteppingAsync=True\n"
        "MaxSubstepDeltaTime=0.002\n"
        "MaxSubsteps=9\n"
        "MaxPhysicsDeltaTime=0.016667\n"
        "SomeOtherKey=Stay\n",
        encoding="utf-8",
    )
    data = json.loads((game / "CleanGame.uproject").read_text(encoding="utf-8"))
    data["Modules"] = [{"Name": "CleanGame", "Type": "Runtime", "LoadingPhase": "Default"}]
    (game / "CleanGame.uproject").write_text(json.dumps(data, indent="\t") + "\n", encoding="utf-8")
    (game / "Source").mkdir()
    (game / "Source" / "CleanGame.Target.cs").write_text("existing-target", encoding="utf-8")

    second = install.install(project_dir=game, repo_root=repo, demo="phantomx")
    assert marker.read_text(encoding="utf-8") == "keep"
    assert mesh.read_text(encoding="utf-8") == "original-mesh"
    assert any("skipped plugin" in line for line in second)
    assert any("skipped SK_PhantomX.uasset" in line for line in second)

    install.upsert_physics_ini(game / "Config" / "DefaultEngine.ini")
    ini = (game / "Config" / "DefaultEngine.ini").read_text(encoding="utf-8")
    assert "bTickPhysicsAsync=False" in ini
    assert "bSubstepping=True" in ini
    assert "MaxSubstepDeltaTime=0.002" in ini
    assert "MaxSubsteps=9" in ini
    assert "MaxPhysicsDeltaTime=0.016667" in ini
    assert "SomeOtherKey=Stay" in ini
    assert (game / "Source" / "CleanGame.Target.cs").read_text(encoding="utf-8") == "existing-target"

    plugin_descriptor = repo / "engine" / "Plugins" / "UERLEngine" / "UERLEngine.uplugin"
    plugin_descriptor.write_text('{"forced": true}\n', encoding="utf-8")
    mesh_source = repo / "engine" / "Content" / "Robots" / "PhantomX" / "SK_PhantomX.uasset"
    mesh_source.write_text("new-mesh", encoding="utf-8")
    install.install(project_dir=game, repo_root=repo, force=True, demo="phantomx")
    assert not marker.exists()
    assert (game / "Plugins" / "UERLEngine" / "UERLEngine.uplugin").read_text(encoding="utf-8") == '{"forced": true}\n'
    assert mesh.read_text(encoding="utf-8") == "new-mesh"


@pytest.mark.parametrize("redirected", ["plugin", "plugins", "ancestor", "broken"])
def test_force_install_refuses_redirected_destination(
    redirected: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    repo, game = _layout(tmp_path)
    outside = tmp_path / "separate fixture"
    _write(outside / "do-not-change.txt", "outside")
    if redirected == "plugins":
        link = game / "Plugins"
    elif redirected == "ancestor":
        link = tmp_path / "linked game"
    else:
        link = game / "Plugins" / "UERLEngine"
    link.parent.mkdir(parents=True, exist_ok=True)
    link_target = {
        "ancestor": game,
        "broken": tmp_path / "missing",
        "plugins": outside,
        "plugin": outside,
    }[redirected]
    try:
        link.symlink_to(link_target, target_is_directory=True)
    except OSError as exc:
        pytest.skip(f"directory symlink unavailable: {exc}")

    # Never perform a replacement on a redirected path, even against the broken baseline.
    def forbid_replacement(*_args: object, **_kwargs: object) -> None:
        raise AssertionError("installer reached a write on a redirected destination")

    monkeypatch.setattr(shutil, "rmtree", forbid_replacement)
    monkeypatch.setattr(shutil, "copytree", forbid_replacement)
    project = link if redirected == "ancestor" else game
    with pytest.raises(project_installer.InstallError, match="redirect"):
        project_installer.install(project_dir=project, repo_root=repo, force=True)

    assert link.is_symlink()
    assert (outside / "do-not-change.txt").read_text(encoding="utf-8") == "outside"
    assert not list(outside.glob("UERLEngine*"))


def test_force_install_refuses_junction_reparse_attribute(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    repo, game = _layout(tmp_path)
    destination = game / "Plugins" / "UERLEngine"
    _write(destination / "old.txt", "old")
    path_lstat = Path.lstat

    def lstat(path: Path) -> object:
        info = path_lstat(path)
        if path == destination.parent:
            return SimpleNamespace(st_mode=info.st_mode, st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT)
        return info

    def forbid_replacement(*_args: object, **_kwargs: object) -> None:
        raise AssertionError("installer reached a write on a reparse point")

    monkeypatch.setattr(Path, "lstat", lstat)
    monkeypatch.setattr(shutil, "rmtree", forbid_replacement)
    monkeypatch.setattr(shutil, "copytree", forbid_replacement)
    with pytest.raises(project_installer.InstallError, match="redirect"):
        project_installer.install(project_dir=game, repo_root=repo, force=True)
    assert (destination / "old.txt").read_text(encoding="utf-8") == "old"


@pytest.mark.parametrize("fail_at", ["copy", "swap", "rollback", "after-swap"])
def test_force_install_keeps_previous_plugin_when_replacement_fails(
    fail_at: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    repo, game = _layout(tmp_path)
    destination = game / "Plugins" / "UERLEngine"
    _write(destination / "old.txt", "old version")
    project = game / "CleanGame.uproject"
    before = project.read_bytes()
    real_rename = Path.rename

    def fail_copy(_src: Path, target: Path, **_kwargs: object) -> Path:
        _write(target / "partially-copied.txt", "incomplete")
        raise OSError("injected copy failure")

    def rename(source: Path, target: Path) -> Path:
        if target == destination and (
            fail_at == "rollback" or (fail_at == "swap" and not (source / "old.txt").is_file())
        ):
            raise OSError("injected rename failure")
        return real_rename(source, target)

    def fail_enable(_project: Path) -> str:
        raise OSError("injected project update failure")

    if fail_at == "copy":
        monkeypatch.setattr(shutil, "copytree", fail_copy)
    elif fail_at == "after-swap":
        monkeypatch.setattr(project_installer, "enable_plugins", fail_enable)
    monkeypatch.setattr(Path, "rename", rename)
    with pytest.raises(project_installer.InstallError) as error:
        project_installer.install(project_dir=game, repo_root=repo, force=True)
    assert project.read_bytes() == before
    markers = list(game.rglob("old.txt"))
    assert len(markers) == 1
    assert markers[0].read_text(encoding="utf-8") == "old version"
    if fail_at == "rollback":
        assert not destination.exists()
        assert str(markers[0].parent) in str(error.value)
    else:
        assert markers == [destination / "old.txt"]
        assert sorted(item.name for item in destination.parent.iterdir()) == ["UERLEngine"]
        assert not list(game.glob(".kinegen-install-*"))


def test_from_package_copies_the_given_directory(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)
    package = tmp_path / "package"
    _write(package / "UERLEngine.uplugin", '{"from": "package"}\n')
    _write(package / "Binaries" / "Win64" / "UnrealEditor-UERLInterface.dll", "dll")

    install.install(project_dir=game, repo_root=repo, from_package=package)

    copied = game / "Plugins" / "UERLEngine" / "UERLEngine.uplugin"
    assert copied.read_text(encoding="utf-8") == '{"from": "package"}\n'
    assert (game / "Plugins" / "UERLEngine" / "Binaries" / "Win64" / "UnrealEditor-UERLInterface.dll").is_file()


def test_unknown_demo_is_rejected(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)

    with pytest.raises(install.InstallError, match="unknown demo"):
        install.install(project_dir=game, repo_root=repo, demo="cartpole")


def test_preflight_is_read_only_and_classifies_default_ue58_as_advisory(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)

    before = install.check_project(project_dir=game)
    assert not all(check.passed for check in before)

    install.install(project_dir=game, repo_root=repo)
    after = {check.name: check for check in install.check_project(project_dir=game)}
    assert after["plugins"].severity == "pass"
    assert after["plugin"].severity == "pass"
    assert after["physics"].passed is True
    assert after["physics"].severity == "advisory"
    assert after["physics"].tier == "InstabilityRisk"
    assert after["packaging"].passed is True
    assert after["packaging"].severity == "advisory"

    strict_after = {check.name: check for check in install.check_project(project_dir=game, strict_physics=True)}
    assert strict_after["physics"].passed is False
    assert strict_after["physics"].severity == "fail"
    assert strict_after["physics"].tier == "InstabilityRisk"

    install.upsert_physics_ini(game / "Config" / "DefaultEngine.ini")
    install.scaffold_game_module(game, game / "CleanGame.uproject")
    ready = {check.name: check for check in install.check_project(project_dir=game, strict_physics=True)}
    assert all(check.passed and check.severity == "pass" for check in ready.values())
    assert ready["physics"].tier == "Ready"


def test_preflight_rejects_async_physics_and_accepts_prebuilt_game_binaries(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)
    install.install(project_dir=game, repo_root=repo)

    _write(
        game / "Config" / "DefaultEngine.ini",
        "[/Script/Engine.PhysicsSettings]\nbTickPhysicsAsync=True\nAsyncFixedTimeStepSize=0.005\n",
    )
    _write(
        game / "Plugins" / "UERLEngine" / "Binaries" / "Win64" / "UnrealGame-UERLInterface.dll",
        "prebuilt",
    )

    checks = {check.name: check for check in install.check_project(project_dir=game, strict_physics=False)}
    assert not checks["physics"].passed
    assert checks["physics"].severity == "fail"
    assert checks["physics"].tier == "Unsupported"
    assert "bTickPhysicsAsync" in checks["physics"].detail
    assert checks["packaging"].severity == "pass"
    assert "UnrealGame-UERLInterface.dll" in checks["packaging"].detail


def test_preflight_reports_invalid_artifact_and_physics_failure(tmp_path: Path) -> None:
    install = _load()
    repo, game = _layout(tmp_path)
    install.install(project_dir=game, repo_root=repo)
    install.upsert_physics_ini(game / "Config" / "DefaultEngine.ini")

    ini_path = game / "Config" / "DefaultEngine.ini"
    ini_path.write_text(
        ini_path.read_text(encoding="utf-8").replace("MaxSubsteps=7", "MaxSubsteps=1"),
        encoding="utf-8",
    )
    artifact = tmp_path / "invalid.onnx"
    artifact.write_bytes(b"not an artifact")

    advisories = {
        check.name
        for check in install.check_project(project_dir=game, artifact=artifact)
        if check.severity == "advisory"
    }
    failed = {check.name for check in install.check_project(project_dir=game, artifact=artifact) if not check.passed}
    assert "physics" in advisories
    assert "artifact" in failed


def test_force_install_into_source_host_preserves_plugin(tmp_path: Path) -> None:
    installer = _load()
    repo, _ = _layout(tmp_path)
    host = repo / "engine"
    _write(host / "Host.uproject", "{}")
    descriptor = host / "Plugins" / "UERLEngine" / "UERLEngine.uplugin"
    original = descriptor.read_bytes()
    with pytest.raises(installer.InstallError, match="overlap"):
        installer.install(project_dir=host, repo_root=repo, force=True)
    assert descriptor.read_bytes() == original


def test_missing_demo_asset_rejects_install_before_mutating_project(tmp_path: Path) -> None:
    installer = _load()
    repo, game = _layout(tmp_path)
    (repo / "engine/Content/Robots/PhantomX/PA_PhantomX.uasset").unlink()
    original = (game / "CleanGame.uproject").read_bytes()
    with pytest.raises(installer.InstallError, match="missing"):
        installer.install(project_dir=game, repo_root=repo, demo="phantomx")
    assert list(game.iterdir()) == [game / "CleanGame.uproject"]
    assert (game / "CleanGame.uproject").read_bytes() == original


def test_force_install_rejects_invalid_package_without_removing_existing_plugin(tmp_path: Path) -> None:
    installer = _load()
    repo, game = _layout(tmp_path)
    installer.install(project_dir=game, repo_root=repo)
    descriptor = game / "Plugins/UERLEngine/UERLEngine.uplugin"
    original = descriptor.read_bytes()
    package = tmp_path / "wrong-package"
    package.mkdir()
    with pytest.raises(installer.InstallError, match="descriptor"):
        installer.install(project_dir=game, repo_root=repo, from_package=package, force=True)
    assert descriptor.read_bytes() == original


@pytest.mark.parametrize("value", ["0", "-0.005", "nan", "inf"])
def test_preflight_rejects_invalid_physics_step_and_explicit_apply_repairs_it(tmp_path: Path, value: str) -> None:
    installer = _load()
    repo, game = _layout(tmp_path)
    installer.install(project_dir=game, repo_root=repo)
    installer.upsert_physics_ini(game / "Config/DefaultEngine.ini")
    ini = game / "Config/DefaultEngine.ini"
    ini.write_text(ini.read_text().replace("MaxSubstepDeltaTime=0.005", f"MaxSubstepDeltaTime={value}"))
    physics_check = next(check for check in installer.check_project(project_dir=game) if check.name == "physics")
    assert not physics_check.passed
    assert physics_check.tier == "Unsupported"

    plan = installer.plan_physics_ini_changes(ini)
    assert plan.changed is True
    assert ("MaxSubstepDeltaTime", value, "0.005") in plan.changes
    assert "project-wide" in plan.impact_summary
    assert f"MaxSubstepDeltaTime={value}" in ini.read_text()

    installer.upsert_physics_ini(ini)
    assert all(check.passed for check in installer.check_project(project_dir=game, strict_physics=True))
    assert "MaxSubstepDeltaTime=0.005" in ini.read_text()


@pytest.mark.parametrize(
    "physics_dt,decimation,host_dt,correct_dt,correct_steps",
    [(0.002, 7, 0.005, 0.002, 7), (0.005, 8, 0.005, 0.005, 8), (0.005, 7, 0.002, 0.002, 18)],
)
def test_preflight_and_opt_in_apply_honor_artifact_timing(
    tmp_path: Path,
    physics_dt: float,
    decimation: int,
    host_dt: float,
    correct_dt: float,
    correct_steps: int,
) -> None:
    from dataclasses import replace

    from kinegen.policy.artifact import ArtifactTiming, PolicyArtifact

    installer = _load()
    repo, game = _layout(tmp_path)
    installer.install(project_dir=game, repo_root=repo)
    ini = game / "Config/DefaultEngine.ini"
    installer.upsert_physics_ini(ini)
    ini.write_text(ini.read_text().replace("MaxSubstepDeltaTime=0.005", f"MaxSubstepDeltaTime={host_dt}"))
    fixture = REPO_ROOT / "tests/parity/cases/artifact/tiny_mlp.onnx"
    policy = replace(PolicyArtifact.read(fixture), timing=ArtifactTiming(physics_dt, 1, decimation))
    artifact = tmp_path / "policy.onnx"
    policy.write(artifact)
    before = ini.read_bytes()

    checks = installer.check_project(project_dir=game, artifact=artifact, strict_physics=True)
    assert next(check for check in checks if check.name == "artifact").passed
    assert not next(check for check in checks if check.name == "physics").passed
    assert ini.read_bytes() == before

    installer.upsert_physics_ini(ini, timing=policy.timing)
    checks_after = installer.check_project(project_dir=game, artifact=artifact, strict_physics=True)
    assert next(check for check in checks_after if check.name == "physics").passed
    text_after = ini.read_text()
    assert f"MaxSubstepDeltaTime={correct_dt:g}" in text_after
    assert f"MaxSubsteps={correct_steps}" in text_after


def test_existing_third_person_project_non_invasive_acceptance(tmp_path: Path) -> None:
    repo, game = _layout(tmp_path)
    uproject = game / "ThirdPersonGame.uproject"
    (game / "CleanGame.uproject").unlink()
    _write(
        uproject,
        json.dumps(
            {
                "FileVersion": 3,
                "EngineAssociation": "5.8",
                "Modules": [{"Name": "ThirdPersonGame", "Type": "Runtime", "LoadingPhase": "Default"}],
            },
            indent="\t",
        )
        + "\n",
    )
    _write(game / "Source" / "ThirdPersonGame.Target.cs", "// existing target\n")
    ini_path = game / "Config" / "DefaultEngine.ini"
    original_ini = (
        "[/Script/EngineSettings.GameMapsSettings]\n"
        "GlobalDefaultGameMode=/Game/ThirdPerson/Blueprints/BP_ThirdPersonGameMode.BP_ThirdPersonGameMode_C\n\n"
        "[/Script/Engine.PhysicsSettings]\n"
        "bTickPhysicsAsync=True\n"
        "AsyncFixedTimeStepSize=0.033333\n"
        "DefaultGravityZ=-980.0\n"
    )
    _write(ini_path, original_ini)

    assert deploy.main(["--project", str(game), "--repo-root", str(repo)]) == 0
    assert ini_path.read_text(encoding="utf-8") == original_ini
    assert (game / "Source" / "ThirdPersonGame.Target.cs").read_text(encoding="utf-8") == "// existing target\n"

    assert deploy.main(["--project", str(game), "--check"]) == 1
    assert ini_path.read_text(encoding="utf-8") == original_ini

    assert deploy.main(["--project", str(game), "--apply-physics", "--dry-run"]) == 0
    assert ini_path.read_text(encoding="utf-8") == original_ini

    assert deploy.main(["--project", str(game), "--apply-physics"]) == 0
    updated_ini = ini_path.read_text(encoding="utf-8")
    assert "GlobalDefaultGameMode=/Game/ThirdPerson/Blueprints/BP_ThirdPersonGameMode" in updated_ini
    assert "DefaultGravityZ=-980.0" in updated_ini
    assert "bTickPhysicsAsync=False" in updated_ini
    assert "bSubstepping=True" in updated_ini
    assert deploy.main(["--project", str(game), "--check", "--strict-physics"]) == 0


def test_application_project_installer_is_importable_directly(tmp_path: Path) -> None:
    from kinegen.application import project_installer

    repo, game = _layout(tmp_path)
    project_installer.install(project_dir=game, repo_root=repo)
    checks = project_installer.check_project(project_dir=game)
    assert all(check.passed for check in checks)
    data = json.loads((game / "CleanGame.uproject").read_text(encoding="utf-8"))
    enabled = {entry["Name"]: entry["Enabled"] for entry in data["Plugins"]}
    assert enabled == {"UERLEngine": True, "NNERuntimeORT": True}
