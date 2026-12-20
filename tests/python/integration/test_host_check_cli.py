from __future__ import annotations

import json
from pathlib import Path

import pytest

from kinegen.cli.main import main
from kinegen.host import profile as host_profile_module


def test_missing_config_is_machine_readable(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", tmp_path / "missing.toml")
    assert main(["check", "host", "--json"]) == 1
    result = json.loads(capsys.readouterr().out)
    assert result["ok"] is False
    assert result["error"]["code"] == "HOST_CONFIG_MISSING"


def test_cli_uses_repo_config_and_explicit_override_without_starting_processes(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    def forbid_process(*args: object, **kwargs: object) -> None:
        pytest.fail("static host checks must not start a process")

    monkeypatch.setattr("subprocess.Popen", forbid_process)
    config = tmp_path / ".kinegen.toml"
    config.write_text("ue_root = 'UE_5.8'\nproject = 'config.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config)
    override = tmp_path / "explicit.uproject"
    assert main(["check", "host", "--project", str(override), "--json"]) == 1
    report = json.loads(capsys.readouterr().out)
    assert report["selected"]["project"] == str(override)
    assert report["selected"]["ue_root"] == str((tmp_path / "UE_5.8").resolve())
    assert report["selected"]["ue_executable"] == str(
        (tmp_path / "UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()
    )
    assert report["selected"]["sources"] == {"ue_root": "config", "ue_executable": "derived", "project": "explicit"}
    assert "runtime readiness are unverified" in report["scope"]
    assert all(check["action"] for check in report["checks"] if not check["ok"])


def test_text_output_includes_sources_and_actions(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    config = tmp_path / ".kinegen.toml"
    config.write_text("ue_root = 'missing_ue'\nproject = 'missing.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config)
    assert main(["check", "host"]) == 1
    output = capsys.readouterr().out
    assert "source=config" in output
    assert "action: " in output
    assert "[FAIL] UE_EXECUTABLE_MISSING" in output


def test_init_cli_writes_config_without_validation_when_no_check(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    ue_root = tmp_path / "UE_5.8"
    (ue_root / "Engine/Binaries/Win64").mkdir(parents=True)
    (ue_root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe").write_bytes(b"exe")
    (ue_root / "Engine/Build/BatchFiles").mkdir(parents=True)
    (ue_root / "Engine/Build/BatchFiles/Build.bat").write_text("@echo off\n", encoding="utf-8")
    project = tmp_path / "UERLHost.uproject"
    project.write_text("{}", encoding="utf-8")
    config = tmp_path / ".kinegen.toml"
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config)

    assert main(["init", "--ue-root", str(ue_root), "--project", str(project), "--no-check"]) == 0
    out = capsys.readouterr().out
    assert "[INIT] config=" in out
    assert config.is_file()
