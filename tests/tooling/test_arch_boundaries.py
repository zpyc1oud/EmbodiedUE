"""Negative and positive unit tests for scripts/check_arch_boundaries.py."""

from __future__ import annotations

import json
from pathlib import Path

from scripts.check_arch_boundaries import (
    REPO_ROOT,
    RULE_CPP_ROBOT_HARDCODE,
    RULE_PLUGIN_GAME_REF,
    RULE_PY_PACKAGE_DIRECTION,
    RULE_STALE_SURFACE_BAN,
    RULE_UE_BUILD_CLOSURE,
    RULE_UE_PLUGIN_SPLIT,
    main,
    run_boundary_checks,
)


def test_real_repository_passes_all_boundary_rules() -> None:
    report = run_boundary_checks(REPO_ROOT)
    assert report.ok, f"Unexpected boundary violations: {report.violations}"


def test_plugin_split_rejects_training_module_and_forbidden_plugin(tmp_path: Path) -> None:
    uplugin = tmp_path / "engine/Plugins/UERLEngine/UERLEngine.uplugin"
    uplugin.parent.mkdir(parents=True)
    uplugin.write_text(
        json.dumps(
            {
                "Modules": [{"Name": "UERLPolicy"}, {"Name": "UERLWorker"}],
                "Plugins": [
                    {"Name": "NNERuntimeORT", "Enabled": True},
                    {"Name": "UERLTraining", "Enabled": True},
                ],
            }
        ),
        encoding="utf-8",
    )
    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_PLUGIN_SPLIT}))
    assert not report.ok
    messages = [item.message for item in report.violations]
    assert any("UERLWorker" in msg for msg in messages)
    assert any("UERLTraining" in msg for msg in messages)


def test_build_closure_rejects_transitive_socket_and_worker_deps(tmp_path: Path) -> None:
    policy_build = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/UERLPolicy.Build.cs"
    robot_build = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/UERLRobot.Build.cs"
    policy_build.parent.mkdir(parents=True)
    robot_build.parent.mkdir(parents=True)
    policy_build.write_text(
        'PublicDependencyModuleNames.AddRange(new string[] { "UERLRobot" });\n',
        encoding="utf-8",
    )
    robot_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new string[] { "Sockets", "UERLWorker" });\n',
        encoding="utf-8",
    )
    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert not report.ok
    assert any("UERLPolicy" in item.path and "Sockets" in item.message for item in report.violations)


def test_cpp_hardcode_gate_catches_robot_names_and_training_refs_but_ignores_comments_and_tests(
    tmp_path: Path,
) -> None:
    prod_cpp = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Sample.cpp"
    test_cpp = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/SampleTests.cpp"
    prod_cpp.parent.mkdir(parents=True)
    test_cpp.parent.mkdir(parents=True)
    prod_cpp.write_text(
        "// CartPole comment is allowed\n"
        '/* PhantomX block comment is allowed */\n'
        '#include "UERLWorkerRuntime.h"\n'
        'const TCHAR* Bad = TEXT("PhantomX");\n',
        encoding="utf-8",
    )
    test_cpp.write_text('const TCHAR* TestFixture = TEXT("PhantomX");\n', encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_ROBOT_HARDCODE}))
    assert not report.ok
    assert all("Tests" not in item.path for item in report.violations)
    lines = {item.line for item in report.violations}
    assert lines == {3, 4}


def test_python_package_direction_rejects_reverse_imports(tmp_path: Path) -> None:
    policy_file = tmp_path / "src/uerl/policy/leak.py"
    mdp_file = tmp_path / "src/uerl/core/mdp/leak.py"
    policy_file.parent.mkdir(parents=True)
    mdp_file.parent.mkdir(parents=True)
    policy_file.write_text("from uerl.training import export\n", encoding="utf-8")
    mdp_file.write_text("import uerl.tasks.phantomx\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PY_PACKAGE_DIRECTION}))
    assert not report.ok
    assert len(report.violations) == 2
    assert main(["--root", str(tmp_path), "--rule", RULE_PY_PACKAGE_DIRECTION, "--json"]) == 1


def test_stale_surface_ban_rejects_retired_format_and_scripts(tmp_path: Path) -> None:
    stale_doc = tmp_path / "docs/stale.md"
    changelog = tmp_path / "CHANGELOG.md"
    stale_doc.parent.mkdir(parents=True)
    stale_doc.write_text(
        "Use policy.uerlpol2 with scripts/install_into_project.py\n"
        "Or pass --resume-normalization frozen\n",
        encoding="utf-8",
    )
    changelog.write_text("Historical mention of .uerlpol2 is allowed in CHANGELOG.\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_STALE_SURFACE_BAN}))
    assert not report.ok
    assert all(item.path == "docs/stale.md" for item in report.violations)
    assert {item.line for item in report.violations} == {1, 2}


def test_plugin_game_ref_catches_ascii_utf16_and_lfs_pointers_but_allows_plugin_self_refs(tmp_path: Path) -> None:
    content = tmp_path / "engine/Plugins/UERLEngine/Content"
    content.mkdir(parents=True)
    magic = b"\xc1\x83\x2a\x9e"
    (content / "Clean.uasset").write_bytes(magic + b"\x00/UERLEngine/Samples/Robot/SK_Robot\x00")
    (content / "BadAscii.uasset").write_bytes(magic + b"\x00/Game/Robots/PhantomX/SK_PhantomX\x00")
    (content / "BadUtf16.uasset").write_bytes(magic + "/UERLTraining/Maps/Train".encode("utf-16-le"))
    (content / "Pointer.uasset").write_bytes(b"version https://git-lfs.github.com/spec/v1\noid sha256:abc\n")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PLUGIN_GAME_REF}))
    assert not report.ok
    by_name = {Path(item.path).name: item for item in report.violations}
    assert "Clean.uasset" not in by_name
    assert by_name["BadAscii.uasset"].severity == "error"
    assert "/Game/Robots/PhantomX/SK_PhantomX" in by_name["BadAscii.uasset"].message
    assert by_name["BadUtf16.uasset"].severity == "error"
    assert "/UERLTraining/Maps/Train" in by_name["BadUtf16.uasset"].message
    assert by_name["Pointer.uasset"].severity == "warning"
