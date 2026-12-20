from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace

import pytest

from kinegen.cli import deploy
from kinegen.host import profile as host_profile_module
from kinegen.tasks.phantomx import PHANTOMX_TASK_ID


def _artifact_tree(root: Path) -> tuple[Path, Path]:
    run_directory = root / "runs" / PHANTOMX_TASK_ID / "20260923-150000-walk"
    artifact = run_directory / "exported" / f"{PHANTOMX_TASK_ID}.onnx"
    artifact.parent.mkdir(parents=True)
    artifact.write_bytes(b"artifact")
    (run_directory / "command.txt").write_text("train\n", encoding="utf-8")
    project = root / "Game" / "Game.uproject"
    project.parent.mkdir()
    project.write_text("{}\n", encoding="utf-8")
    return project, artifact


def test_deploy_check_prints_the_import_command_without_installing(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.chdir(tmp_path)
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text('ue_root = "UE_5.8"\nproject = "Game/Game.uproject"\n', encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    project, artifact = _artifact_tree(tmp_path)
    fixture = Path(__file__).resolve().parents[2] / "parity/cases/artifact/tiny_mlp.onnx"
    artifact.write_bytes(fixture.read_bytes())
    seen: dict[str, object] = {}

    def check_project(*, project_dir: Path, artifact: Path | None) -> tuple[SimpleNamespace, ...]:
        seen["project"] = project_dir
        seen["artifact"] = artifact
        return (
            SimpleNamespace(name="plugins", passed=True, detail="ok", severity="pass", tier=None),
            SimpleNamespace(
                name="physics",
                passed=True,
                detail="advisory timing",
                severity="advisory",
                tier="InstabilityRisk",
            ),
        )

    monkeypatch.setattr(deploy, "check_project", check_project)
    monkeypatch.setattr(
        deploy,
        "install",
        lambda **_kwargs: (_ for _ in ()).throw(AssertionError("install should not run")),
    )
    monkeypatch.setattr(deploy, "resolve_project", lambda project_dir: (project.parent, project))

    assert deploy.main(["--project", str(project), "--check", "--task", PHANTOMX_TASK_ID, "--artifact", "latest"]) == 0

    output = capsys.readouterr().out
    assert Path(str(seen["artifact"])).resolve() == artifact.resolve()
    assert "[PASS] plugins: ok" in output
    assert "[WARN] physics: advisory timing" in output
    assert "[DIFF]" in output
    assert "+[/Script/Engine.PhysicsSettings]" in output
    assert "UERLPolicyImport" in output
    assert "-robotmesh=/Game/Robots/PhantomX/SK_PhantomX" in output
    assert "-replaceexisting" not in output


def test_deploy_check_strict_physics_returns_nonzero_on_advisory(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    project, _artifact = _artifact_tree(tmp_path)
    assert deploy.main(["--project", str(project), "--check", "--strict-physics"]) == 1
    output = capsys.readouterr().out
    assert "[FAIL] physics:" in output


def test_deploy_apply_physics_dry_run_and_apply(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    project, _artifact = _artifact_tree(tmp_path)
    ini_path = project.parent / "Config" / "DefaultEngine.ini"

    assert deploy.main(["--project", str(project), "--apply-physics", "--dry-run"]) == 0
    dry_out = capsys.readouterr().out
    assert "[IMPACT]" in dry_out
    assert "[DRY-RUN] No files modified" in dry_out
    assert "+bSubstepping=True" in dry_out
    assert not ini_path.exists()

    assert deploy.main(["--project", str(project), "--apply-physics"]) == 0
    apply_out = capsys.readouterr().out
    assert "wrote deploy physics keys" in apply_out
    assert ini_path.is_file()
    assert "bSubstepping=True" in ini_path.read_text(encoding="utf-8")


@pytest.mark.parametrize("mode", [["--check"], ["--apply-physics", "--dry-run"], ["--apply-physics"]])
@pytest.mark.parametrize("failure", ["unannotated", "corrupt", "unreadable", "missing"])
def test_deploy_rejects_explicit_invalid_physics_policy_before_planning(
    failure: str, mode: list[str], tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    from kinegen.policy.artifact import PolicyArtifact

    project, artifact = _artifact_tree(tmp_path)
    ini = project.parent / "Config" / "DefaultEngine.ini"
    ini.parent.mkdir()
    ini.write_bytes(b"[/Script/Engine.PhysicsSettings]\nbTickPhysicsAsync=True\n")
    before = ini.read_bytes()
    if failure == "unannotated":
        from tests.python.builders import build_tiny_mlp_onnx

        artifact.write_bytes(build_tiny_mlp_onnx(4, 2))
    elif failure == "unreadable":

        def denied(_path: Path) -> PolicyArtifact:
            raise PermissionError("injected permission denial")

        monkeypatch.setattr(PolicyArtifact, "read", denied)
    elif failure == "missing":
        artifact = artifact.with_name("missing.onnx")

    assert deploy.main(["--project", str(project), "--artifact", str(artifact), *mode]) == 1
    captured = capsys.readouterr()
    output = captured.out + captured.err
    assert "[FAIL]" in output
    assert "[IMPACT]" not in output
    assert "[DIFF]" not in output
    assert ini.read_bytes() == before


def test_deploy_import_stops_when_the_editor_is_missing(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.chdir(tmp_path)
    project, _artifact = _artifact_tree(tmp_path)
    monkeypatch.setattr(deploy, "check_project", lambda **_kwargs: ())
    monkeypatch.setattr(deploy, "install", lambda **_kwargs: ["copied plugin"])
    monkeypatch.setattr(deploy, "resolve_project", lambda project_dir: (project.parent, project))

    assert (
        deploy.main(
            [
                "--project",
                str(project),
                "--task",
                PHANTOMX_TASK_ID,
                "--artifact",
                "latest",
                "--import",
                "--ue-executable",
                str(tmp_path / "missing-editor.exe"),
            ]
        )
        == 1
    )

    assert "Unreal Editor not found" in capsys.readouterr().out


def test_deploy_uses_repo_config_and_allows_explicit_override(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.chdir(tmp_path)
    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text('ue_root = "ConfiguredUE"\nproject = "Game/Game.uproject"\n', encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    project, _artifact = _artifact_tree(tmp_path)
    override_editor = tmp_path / "OverrideEditor.exe"

    monkeypatch.setattr(
        deploy,
        "check_project",
        lambda **_kwargs: (SimpleNamespace(name="ok", passed=True, detail="", severity="pass", tier=None),),
    )
    monkeypatch.setattr(deploy, "resolve_project", lambda project_dir: (project.parent, project))

    assert (
        deploy.main(
            [
                "--project",
                str(project),
                "--check",
                "--task",
                PHANTOMX_TASK_ID,
                "--artifact",
                "latest",
            ]
        )
        == 0
    )
    out_profile = capsys.readouterr().out
    assert str((tmp_path / "ConfiguredUE/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()) in out_profile

    assert (
        deploy.main(
            [
                "--project",
                str(project),
                "--check",
                "--task",
                PHANTOMX_TASK_ID,
                "--artifact",
                "latest",
                "--ue-executable",
                str(override_editor),
            ]
        )
        == 0
    )
    out_override = capsys.readouterr().out
    assert str(override_editor.resolve()) in out_override
    assert "ConfiguredUE" not in out_override


def test_deploy_init_cpp_target_dry_run_and_apply(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    project_dir = tmp_path / "MyBPGame"
    project_dir.mkdir()
    uproject = project_dir / "MyBPGame.uproject"
    uproject.write_text('{"FileVersion": 3, "EngineAssociation": "5.8"}\n', encoding="utf-8")

    assert deploy.main(["--project", str(project_dir), "--init-cpp-target", "--dry-run"]) == 0
    dry_out = capsys.readouterr().out
    assert "[DRY-RUN] will scaffold minimal C++ game module MyBPGame" in dry_out
    assert not (project_dir / "Source").exists()

    assert deploy.main(["--project", str(project_dir), "--init-cpp-target"]) == 0
    output = capsys.readouterr().out
    assert "scaffolded empty C++ game module MyBPGame" in output
    assert (project_dir / "Source" / "MyBPGame.Target.cs").is_file()
    assert not (project_dir / "Plugins").exists()
    assert not (project_dir / "Config").exists()


@pytest.mark.parametrize(
    "flags",
    [
        ["--project", "Game.uproject", "--check", "--artifact", "policy.onnx", "--import"],
        ["--project", "Game.uproject", "--check", "--init-cpp-target"],
        ["--project", "Game.uproject", "--check", "--apply-physics"],
        ["--project", "Game.uproject", "--dry-run"],
        ["--project", "Game.uproject", "--strict-physics"],
        ["--project", "Game.uproject", "--apply-physics", "--init-cpp-target"],
    ],
)
def test_deploy_rejects_invalid_flag_combinations(flags: list[str]) -> None:
    with pytest.raises(SystemExit):
        deploy.main(flags)
