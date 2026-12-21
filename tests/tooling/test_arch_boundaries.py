from __future__ import annotations

import json
from pathlib import Path

from scripts.checks.check_arch_boundaries import (
    RULE_CPP_CHAOS_CONFINEMENT,
    RULE_CPP_HEADER_HYGIENE,
    RULE_CPP_NNE_CONFINEMENT,
    RULE_CPP_POLICY_CORE_CONFINEMENT,
    RULE_CPP_ROBOT_HARDCODE,
    RULE_CPP_TEST_LAYOUT_PARITY,
    RULE_OPERATOR_REGISTRY_PARITY,
    RULE_PLUGIN_GAME_REF,
    RULE_PY_ESCAPE_HATCH_BUDGET,
    RULE_PY_PACKAGE_DIRECTION,
    RULE_STALE_SURFACE_BAN,
    RULE_UE_BLUEPRINT_ABI_HYGIENE,
    RULE_UE_BUILD_CLOSURE,
    RULE_UE_PLUGIN_SPLIT,
    main,
    run_boundary_checks,
)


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
        "/* PhantomX block comment is allowed */\n"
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
    policy_file = tmp_path / "src/kinegen/policy/leak.py"
    mdp_file = tmp_path / "src/kinegen/core/mdp/leak.py"
    policy_file.parent.mkdir(parents=True)
    mdp_file.parent.mkdir(parents=True)
    policy_file.write_text("from kinegen.training import export\n", encoding="utf-8")
    mdp_file.write_text("import kinegen.tasks.phantomx\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PY_PACKAGE_DIRECTION}))
    assert not report.ok
    assert len(report.violations) == 2
    assert main(["--root", str(tmp_path), "--rule", RULE_PY_PACKAGE_DIRECTION, "--json"]) == 1


def test_stale_surface_ban_rejects_retired_format_and_scripts(tmp_path: Path) -> None:
    stale_doc = tmp_path / "docs/stale.md"
    changelog = tmp_path / "CHANGELOG.md"
    stale_doc.parent.mkdir(parents=True)
    stale_doc.write_text(
        "Use policy.uerlpol2 with scripts/install_into_project.py\nOr pass --resume-normalization frozen\n",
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


def test_operator_registry_parity_catches_drift_and_missing_fixture(tmp_path: Path) -> None:
    py_ops = tmp_path / "src/kinegen/core/mdp/operators.py"
    cpp_ops = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyOperators.cpp"
    cases = tmp_path / "tests/parity/cases/scale"
    py_ops.parent.mkdir(parents=True)
    cpp_ops.parent.mkdir(parents=True)
    cases.mkdir(parents=True)

    py_ops.write_text(
        'register_operator(OperatorSpec(name="scale", arity=1))\n'
        'register_operator(OperatorSpec(name="only_py", arity=1))\n',
        encoding="utf-8",
    )
    cpp_ops.write_text(
        "FUERLPlanOperator Scale;\n"
        'Scale.Name = TEXT("scale");\n'
        "RegisterPlanOperator(Scale);\n"
        "FUERLPlanOperator OnlyCpp;\n"
        'OnlyCpp.Name = TEXT("only_cpp");\n'
        "RegisterPlanOperator(OnlyCpp);\n",
        encoding="utf-8",
    )
    (cases / "basic.json").write_text(json.dumps({"plan": {"ops": [{"op": "scale"}]}}), encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_OPERATOR_REGISTRY_PARITY}))
    assert not report.ok
    messages = [item.message for item in report.violations]
    assert any("only_py" in msg and "missing in C++" in msg for msg in messages)
    assert any("only_cpp" in msg and "missing in Python" in msg for msg in messages)
    assert not any("'scale'" in msg for msg in messages)


def test_cpp_chaos_confinement_blocks_policy_and_public_headers_but_allows_robot_private(
    tmp_path: Path,
) -> None:
    allowed = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/AllowedPhysics.cpp"
    bad_policy = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/LeakyPolicy.cpp"
    bad_public = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Public/LeakyHeader.h"
    allowed.parent.mkdir(parents=True)
    bad_policy.parent.mkdir(parents=True)
    bad_public.parent.mkdir(parents=True)

    allowed.write_text("FPhysicsCommand::ExecuteRead(Handle, [](const auto&) {});\n", encoding="utf-8")
    bad_policy.write_text(
        "// Chaos:: comment is ignored\nMesh->GetBodyInstance();\nMesh->SetAllBodiesSimulatePhysics(true);\n",
        encoding="utf-8",
    )
    bad_public.write_text("Chaos::FPBDRigidParticle* Raw = nullptr;\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_CHAOS_CONFINEMENT}))
    assert not report.ok
    by_path = {(item.path, item.line) for item in report.violations}
    assert ("engine/Plugins/UERLEngine/Source/UERLPolicy/Private/LeakyPolicy.cpp", 2) in by_path
    assert ("engine/Plugins/UERLEngine/Source/UERLPolicy/Private/LeakyPolicy.cpp", 3) in by_path
    assert ("engine/Plugins/UERLEngine/Source/UERLRobot/Public/LeakyHeader.h", 1) in by_path
    assert all("AllowedPhysics.cpp" not in item.path for item in report.violations)


def test_py_escape_hatch_budget_rejects_noqa_unexplained_ignores_and_cast_growth(tmp_path: Path) -> None:
    sample = tmp_path / "src/kinegen/sample_slop.py"
    sample.parent.mkdir(parents=True)
    sample.write_text(
        "from typing import cast\n"
        "a = cast(int, 1)\n"
        "b = cast(int, 2)\n"
        "c = cast(int, 3)\n"
        "d = cast(int, 4)\n"
        "e = cast(int, 5)\n"
        "x = 1  # type: ignore\n"
        "x2 = 1  # type: ignore[misc]\n"
        "y = 2  # noqa\n"
        "z = 3  # noqa: F401\n"
        "# ruff: noqa: E501\n",
        encoding="utf-8",
    )

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PY_ESCAPE_HATCH_BUDGET}))
    assert not report.ok
    messages = [item.message for item in report.violations]
    assert any("Bare '# type: ignore'" in msg for msg in messages)
    assert any("requires an inline reason comment" in msg for msg in messages)
    assert sum("Inline '# noqa' / '# ruff: noqa' suppression is forbidden" in msg for msg in messages) == 3
    assert any("5 cast() calls (budget: 4)" in msg for msg in messages)
    assert any("2 '# type: ignore' comments (budget: 0)" in msg for msg in messages)


def test_py_escape_hatch_budget_blocks_new_file_ignores_and_allows_allowlisted_adapter(tmp_path: Path) -> None:
    new_file = tmp_path / "src/kinegen/new_module.py"
    new_file.parent.mkdir(parents=True)
    new_file.write_text(
        "class NewAdapter(Base):  # type: ignore[misc]  # justified reason\n    pass\n",
        encoding="utf-8",
    )
    blocked = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PY_ESCAPE_HATCH_BUDGET}))
    assert not blocked.ok
    assert any("1 '# type: ignore' comments (budget: 0)" in v.message for v in blocked.violations)
    new_file.unlink()

    former_legacy = tmp_path / "src/kinegen/training/rsl_rl/vecenv.py"
    former_legacy.parent.mkdir(parents=True)
    former_legacy.write_text(
        "class KineGenVecEnvWrapper(VecEnv):  # type: ignore[misc]  # rsl_rl.env.VecEnv is untyped\n    pass\n",
        encoding="utf-8",
    )
    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_PY_ESCAPE_HATCH_BUDGET}))
    assert not report.ok
    assert any("1 '# type: ignore' comments (budget: 0)" in v.message for v in report.violations)


def test_cpp_header_hygiene_requires_pragma_once_and_bans_using_namespace(tmp_path: Path) -> None:
    good = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Public/Good.h"
    bad = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Public/Bad.h"
    good.parent.mkdir(parents=True)
    good.write_text("#pragma once\nstruct FGood {};\n", encoding="utf-8")
    bad.write_text("using namespace std;\nstruct FBad {};\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_HEADER_HYGIENE}))
    assert not report.ok
    assert all(item.path.endswith("Bad.h") for item in report.violations)
    messages = [item.message for item in report.violations]
    assert any("#pragma once" in msg for msg in messages)
    assert any("using namespace" in msg for msg in messages)


def test_ue_blueprint_abi_hygiene_requires_category_on_exposed_macros(tmp_path: Path) -> None:
    hdr = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Public/SampleBp.h"
    hdr.parent.mkdir(parents=True)
    hdr.write_text(
        "#pragma once\n"
        'UFUNCTION(BlueprintCallable, Category="UERL|Policy")\n'
        "void GoodFn();\n"
        "UFUNCTION(BlueprintCallable)\n"
        "void MissingCategoryFn();\n"
        "UPROPERTY(EditAnywhere)\n"
        "float MissingCategoryProp = 0.0f;\n",
        encoding="utf-8",
    )

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BLUEPRINT_ABI_HYGIENE}))
    assert not report.ok
    assert {item.line for item in report.violations} == {4, 6}


def test_cpp_nne_confinement_blocks_nne_types_in_public_headers(tmp_path: Path) -> None:
    hdr = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Public/LeakyNne.h"
    hdr.parent.mkdir(parents=True)
    hdr.write_text(
        '#pragma once\n#include "NNERuntimeCPU.h"\nTSharedPtr<UE::NNE::IModelInstanceCPU> Instance;\n',
        encoding="utf-8",
    )

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_NNE_CONFINEMENT}))
    assert not report.ok
    assert {item.line for item in report.violations} == {2, 3}


def test_cpp_chaos_confinement_blocks_chaos_namespace_outside_private_chaos(tmp_path: Path) -> None:
    leaked = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/LeakyRobot.cpp"
    leaked.parent.mkdir(parents=True)
    leaked.write_text("Chaos::FVec3 BadVec;\n", encoding="utf-8")

    allowed = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/AllowedChaos.cpp"
    allowed.parent.mkdir(parents=True)
    allowed.write_text("Chaos::FVec3 GoodVec;\n", encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_CHAOS_CONFINEMENT}))
    assert not report.ok
    assert [(item.path, item.line) for item in report.violations] == [
        ("engine/Plugins/UERLEngine/Source/UERLRobot/Private/LeakyRobot.cpp", 1)
    ]


def test_cpp_test_layout_parity_enforces_tier_folder_alignment(tmp_path: Path) -> None:
    tests_root = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Tests"
    (tests_root / "Unit").mkdir(parents=True)
    (tests_root / "Integration").mkdir(parents=True)
    (tests_root / "E2E").mkdir(parents=True)

    (tests_root / "Unit/GoodUnitTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGoodUnit, "UERL.Unit.Robot.Good", 0)\n',
        encoding="utf-8",
    )
    (tests_root / "E2E/GoodHarnessTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGoodHarness, "UERL.Harness.Robot.PIE", 0)\n',
        encoding="utf-8",
    )
    (tests_root / "Unit/MisplacedIntegrationTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBadTier, "UERL.Integration.Robot.Misplaced", 0)\n',
        encoding="utf-8",
    )
    (tests_root / "FlatTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlat, "UERL.Unit.Robot.Flat", 0)\n',
        encoding="utf-8",
    )
    (tests_root / "Integration/BadTagTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBadTag, "UERL.Bogus.Robot.Unknown", 0)\n',
        encoding="utf-8",
    )

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_TEST_LAYOUT_PARITY}))
    assert not report.ok
    flagged = {Path(item.path).name for item in report.violations}
    assert flagged == {"MisplacedIntegrationTests.cpp", "FlatTests.cpp", "BadTagTests.cpp"}


def test_cpp_test_layout_parity_handles_ancestor_tests_dir_and_stray_files(tmp_path: Path) -> None:
    repo = tmp_path / "Tests" / "KineGen"
    private_root = repo / "engine/Plugins/UERLEngine/Source/UERLRobot/Private"
    (private_root / "Tests/Unit").mkdir(parents=True)
    (private_root / "Tests/Unit/GoodCustomTests.cpp").write_text(
        'IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FCustom, FBase, "UERL.Unit.Robot.Custom", 0)\n',
        encoding="utf-8",
    )
    (private_root / "StrayTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStray, "UERL.Unit.Robot.Stray", 0)\n',
        encoding="utf-8",
    )
    (private_root / "Tests/Unit/BadPrefixTests.cpp").write_text(
        'IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBadPrefix, "Other.Unit.Robot.BadPrefix", 0)\n',
        encoding="utf-8",
    )

    report = run_boundary_checks(repo, only_rules=frozenset({RULE_CPP_TEST_LAYOUT_PARITY}))
    assert not report.ok
    flagged = {Path(item.path).name for item in report.violations}
    assert flagged == {"StrayTests.cpp", "BadPrefixTests.cpp"}


def test_plugin_split_enforces_explicit_plugin_allowlist(tmp_path: Path) -> None:
    uplugin = tmp_path / "engine/Plugins/UERLEngine/UERLEngine.uplugin"
    uplugin.parent.mkdir(parents=True)
    uplugin.write_text(
        json.dumps(
            {
                "Modules": [{"Name": "UERLPolicy"}],
                "Plugins": [
                    {"Name": "NNERuntimeORT", "Enabled": True},
                    {"Name": "DataValidation", "Enabled": True},
                ],
            }
        ),
        encoding="utf-8",
    )
    ok_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_PLUGIN_SPLIT}))
    assert ok_report.ok, ok_report.violations

    uplugin.write_text(
        json.dumps(
            {
                "Modules": [{"Name": "UERLPolicy"}],
                "Plugins": [
                    {"Name": "NNERuntimeORT", "Enabled": True},
                    {"Name": "DataValidation", "Enabled": True},
                    {"Name": "NavigationSystem", "Enabled": True},
                ],
            }
        ),
        encoding="utf-8",
    )
    bad_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_PLUGIN_SPLIT}))
    assert not bad_report.ok
    assert any("NavigationSystem" in item.message for item in bad_report.violations)
    assert any(
        "DataValidation" in item.remediation and "NNERuntimeORT" in item.remediation for item in bad_report.violations
    )


def test_build_closure_bans_unrealed_and_nneruntimeort_in_engine_runtime_modules(tmp_path: Path) -> None:
    policy_build = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/UERLPolicy.Build.cs"
    editor_build = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicyEditor/UERLPolicyEditor.Build.cs"
    policy_build.parent.mkdir(parents=True)
    editor_build.parent.mkdir(parents=True)

    policy_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new[] { "NNE", "NNERuntimeORT", "UnrealEd" });\n',
        encoding="utf-8",
    )
    editor_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new[] { "UnrealEd" });\n',
        encoding="utf-8",
    )
    bad_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert not bad_report.ok
    policy_violations = [item for item in bad_report.violations if "UERLPolicy.Build.cs" in item.path]
    assert any("NNERuntimeORT" in item.message and "UnrealEd" in item.message for item in policy_violations)
    assert all("UERLPolicyEditor" not in item.path for item in bad_report.violations)

    policy_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new[] { "NNE" });\n',
        encoding="utf-8",
    )
    ok_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert ok_report.ok, ok_report.violations


def test_build_closure_ignores_commented_out_module_names_in_build_cs(tmp_path: Path) -> None:
    policy_build = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/UERLPolicy.Build.cs"
    policy_build.parent.mkdir(parents=True)
    policy_build.write_text(
        "PrivateDependencyModuleNames.AddRange(new[]\n"
        "{\n"
        '    // "UnrealEd" and "NNERuntimeORT" are intentionally not linked\n'
        '    /* "NNERuntimeORT", "UnrealEd" */\n'
        '    "NNE",\n'
        "});\n",
        encoding="utf-8",
    )
    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert report.ok, report.violations


def test_build_closure_bans_unrealed_and_nneruntimeort_in_terrain_module(tmp_path: Path) -> None:
    terrain_build = tmp_path / "engine/Plugins/UERLTraining/Source/UERLTerrain/UERLTerrain.Build.cs"
    terrain_build.parent.mkdir(parents=True)
    terrain_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new[] { "Chaos", "UnrealEd", "NNERuntimeORT" });\n',
        encoding="utf-8",
    )
    bad_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert not bad_report.ok
    assert any(
        "UERLTerrain.Build.cs" in item.path and "UnrealEd" in item.message and "NNERuntimeORT" in item.message
        for item in bad_report.violations
    )

    terrain_build.write_text(
        'PrivateDependencyModuleNames.AddRange(new[] { "Chaos", "ProceduralMeshComponent" });\n',
        encoding="utf-8",
    )
    ok_report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_UE_BUILD_CLOSURE}))
    assert ok_report.ok, ok_report.violations


def test_advance_and_dispatch_is_forbidden_in_policy_robot_public_and_robot_backend(
    tmp_path: Path,
) -> None:
    policy_src = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/LeakyStepper.cpp"
    robot_pub = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLBoundRobotBatch.h"
    robot_chaos = tmp_path / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLBoundRobotBatch.cpp"
    worker_stepper = tmp_path / "engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerChaosStepper.cpp"
    for path in (policy_src, robot_pub, robot_chaos, worker_stepper):
        path.parent.mkdir(parents=True, exist_ok=True)
    policy_src.write_text("Solver->AdvanceAndDispatch_External(0.005f);\n", encoding="utf-8")
    robot_pub.write_text(
        "#pragma once\n// AdvanceAndDispatch_External\nvoid Foo(void* S) { AdvanceAndDispatch_External(S); }\n",
        encoding="utf-8",
    )
    robot_chaos.write_text("Solver->AdvanceAndDispatch_External(0.005f);\n", encoding="utf-8")
    worker_stepper.write_text(
        "Chaos::FPhysicsSolver* S = nullptr;\nS->AdvanceAndDispatch_External(0.005f);\n", encoding="utf-8"
    )

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_CHAOS_CONFINEMENT}))
    assert not report.ok
    paths = {item.path for item in report.violations}
    assert "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/LeakyStepper.cpp" in paths
    assert "engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLBoundRobotBatch.h" in paths
    assert "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLBoundRobotBatch.cpp" in paths
    assert "engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerChaosStepper.cpp" not in paths


def test_policy_core_confinement_rejects_ue_host_headers_and_types(tmp_path: Path) -> None:
    core_header = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyCore.h"
    core_cpp = tmp_path / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyCore.cpp"
    for path in (core_header, core_cpp):
        path.parent.mkdir(parents=True, exist_ok=True)
    core_header.write_text("#pragma once\nclass UWorld;\n", encoding="utf-8")
    core_cpp.write_text('#include "Engine/World.h"\n', encoding="utf-8")

    report = run_boundary_checks(tmp_path, only_rules=frozenset({RULE_CPP_POLICY_CORE_CONFINEMENT}))
    assert not report.ok
    assert {Path(item.path).name for item in report.violations} == {"UERLPolicyCore.h", "UERLPolicyCore.cpp"}
