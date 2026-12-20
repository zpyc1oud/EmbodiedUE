"""Static architectural boundary gate for KineGen.

Checks run locally (pre-commit) and in CI without Unreal Engine:
  - UE_PLUGIN_SPLIT: UERLEngine vs UERLTraining plugin module & plugin boundaries.
  - UE_BUILD_CLOSURE: Transitive Build.cs dependency direction.
  - CPP_ROBOT_HARDCODE: Ban robot-specific hardcoding and training back-refs in UERLEngine C++.
  - PY_PACKAGE_DIRECTION: Enforce Python package dependency direction via AST.
  - STALE_SURFACE_BAN: Reject retired pre-v0.1 formats, scripts, and flags.
  - OPERATOR_REGISTRY_PARITY: Enforce Python/C++ plan operator registry and parity-fixture alignment.
  - CPP_CHAOS_CONFINEMENT: Confine low-level Chaos/BodyInstance APIs to UERLRobot/Private.
  - PY_ESCAPE_HATCH_BUDGET: Ban bare type:ignore/noqa and ratchet per-file cast()/type:ignore counts.
  - CPP_HEADER_HYGIENE: Enforce #pragma once and ban 'using namespace' in plugin C++ headers.
  - UE_BLUEPRINT_ABI_HYGIENE: Require Category= on exposed UFUNCTION/UPROPERTY in UERLEngine headers.
  - CPP_NNE_CONFINEMENT: Ban UE::NNE / NNERuntime headers & types in UERLEngine Public headers.
  - CPP_POLICY_CORE_CONFINEMENT: Keep UERLPolicyCore.* free of UWorld/AActor/GameFramework headers.
  - CPP_TEST_LAYOUT_PARITY: Enforce C++ automation test tier tag vs Private/Tests/{Unit,Integration,E2E}/ parity.
"""

from __future__ import annotations

import argparse
import ast
import json
import re
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Literal

REPO_ROOT = Path(__file__).resolve().parents[2]

RULE_UE_PLUGIN_SPLIT = "UE_PLUGIN_SPLIT"
RULE_UE_BUILD_CLOSURE = "UE_BUILD_CLOSURE"
RULE_CPP_ROBOT_HARDCODE = "CPP_ROBOT_HARDCODE"
RULE_PLUGIN_GAME_REF = "PLUGIN_GAME_REF"
RULE_PY_PACKAGE_DIRECTION = "PY_PACKAGE_DIRECTION"
RULE_STALE_SURFACE_BAN = "STALE_SURFACE_BAN"
RULE_OPERATOR_REGISTRY_PARITY = "OPERATOR_REGISTRY_PARITY"
RULE_CPP_CHAOS_CONFINEMENT = "CPP_CHAOS_CONFINEMENT"
RULE_PY_ESCAPE_HATCH_BUDGET = "PY_ESCAPE_HATCH_BUDGET"
RULE_CPP_HEADER_HYGIENE = "CPP_HEADER_HYGIENE"
RULE_UE_BLUEPRINT_ABI_HYGIENE = "UE_BLUEPRINT_ABI_HYGIENE"
RULE_CPP_NNE_CONFINEMENT = "CPP_NNE_CONFINEMENT"
RULE_CPP_POLICY_CORE_CONFINEMENT = "CPP_POLICY_CORE_CONFINEMENT"
RULE_CPP_TEST_LAYOUT_PARITY = "CPP_TEST_LAYOUT_PARITY"

ALL_RULES: tuple[str, ...] = (
    RULE_UE_PLUGIN_SPLIT,
    RULE_UE_BUILD_CLOSURE,
    RULE_CPP_ROBOT_HARDCODE,
    RULE_PLUGIN_GAME_REF,
    RULE_PY_PACKAGE_DIRECTION,
    RULE_STALE_SURFACE_BAN,
    RULE_OPERATOR_REGISTRY_PARITY,
    RULE_CPP_CHAOS_CONFINEMENT,
    RULE_PY_ESCAPE_HATCH_BUDGET,
    RULE_CPP_HEADER_HYGIENE,
    RULE_UE_BLUEPRINT_ABI_HYGIENE,
    RULE_CPP_NNE_CONFINEMENT,
    RULE_CPP_POLICY_CORE_CONFINEMENT,
    RULE_CPP_TEST_LAYOUT_PARITY,
)

ENGINE_ALLOWED_PLUGINS = frozenset({"NNERuntimeORT", "DataValidation"})
ENGINE_FORBIDDEN_MODULES = frozenset({"UERLWorker", "UERLTransport", "UERLTerrain"})
RUNTIME_FORBIDDEN_DEPS = frozenset(
    {
        "UERLWorker",
        "UERLTransport",
        "UERLTerrain",
        "Sockets",
        "Networking",
        "UERLPolicyEditor",
        "UERLRobotEditor",
        "UnrealEd",
        "NNERuntimeORT",
    }
)
EDITOR_FORBIDDEN_DEPS = frozenset({"UERLWorker", "UERLTransport", "UERLTerrain", "Sockets", "Networking"})
TERRAIN_FORBIDDEN_DEPS = frozenset(
    {"UERLWorker", "UERLProvider", "UERLTransport", "Sockets", "Networking", "UnrealEd", "NNERuntimeORT"}
)

_BUILD_DEP_LIST_PATTERN = r"(?:(?:Public|Private)(?:Dependency|IncludePath)|DynamicallyLoaded)ModuleNames"
_MODULE_DEP_RE = re.compile(
    rf"{_BUILD_DEP_LIST_PATTERN}\.Add(?:Range)?\((.*?)\)\s*;",
    re.DOTALL,
)
_STRING_RE = re.compile(r'"([^"]+)"')
_SINGLE_ADD_RE = re.compile(rf'{_BUILD_DEP_LIST_PATTERN}\.Add\(\s*"([^"]+)"\s*\)')

_CPP_COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
_CPP_ROBOT_LITERAL_RE = re.compile(
    r"\b(?:PhantomX|CartPole|Unitree|Go2|SK_PhantomX|SK_CartPole|SK_Go2|"
    r"PA_PhantomX|PA_CartPole|PA_Go2)\b",
    re.IGNORECASE,
)
_CPP_TRAINING_REF_RE = re.compile(
    r"\b(?:UERLTraining\w*|UERLWorker\w*|UERLTransport\w*|UERLTERRAIN_API)\b|"
    r'#\s*include\s*["<][^">\n]*UERLTerrain[^">\n]*[">]'
)
_LFS_POINTER_PREFIX = b"version https://git-lfs.github.com/"
_UE_ASSET_MAGIC = b"\xc1\x83\x2a\x9e"
_PLUGIN_FORBIDDEN_REF_ASCII_RE = re.compile(rb"/(?:Game|UERLTraining)/[A-Za-z0-9_./-]+")
_PLUGIN_FORBIDDEN_REF_UTF16_RE = re.compile(
    rb"/\x00(?:G\x00a\x00m\x00e\x00|U\x00E\x00R\x00L\x00T\x00r\x00a\x00i\x00n\x00i\x00n\x00g\x00)/\x00(?:[A-Za-z0-9_./-]\x00)+"
)
_STALE_SURFACE_RE = re.compile(
    r"\.uerlpol2\b|"
    r"\bUERLPOL2\b|"
    r"\binstall_into_project\.py\b|"
    r"\bUERLEgyptChaseGameMode\b|"
    r"\bexport_isaac_go2_terrain\.py\b|"
    r"\bimport_isaac_terrain\.py\b|"
    r"\bcheck_training_debug\.py\b|"
    r"\bcompare_policy_traces\.py\b|"
    r"\bdiagnose_training_trace\.py\b|"
    r"--resume-normalization\b"
)
_STALE_SCAN_SUFFIXES = frozenset(
    {".py", ".h", ".cpp", ".cs", ".ini", ".json", ".yaml", ".yml", ".md", ".toml", ".uplugin", ".uproject"}
)
_STALE_SCAN_SKIP_DIRS = frozenset(
    {
        ".git",
        ".venv",
        ".worktrees",
        "__pycache__",
        ".pytest_cache",
        ".mypy_cache",
        ".ruff_cache",
        "Binaries",
        "Intermediate",
        "Saved",
        "references",
        "runs",
        ".scratch",
    }
)
_STALE_SCAN_SKIP_FILES = frozenset(
    {"CHANGELOG.md", "scripts/checks/check_arch_boundaries.py", "tests/tooling/test_arch_boundaries.py"}
)
_CPP_OP_NAME_ASSIGN_RE = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\.Name\s*=\s*TEXT\(\s*"([^"]+)"\s*\)\s*;')
_CPP_OP_REGISTER_RE = re.compile(r"\bRegisterPlanOperator\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*;")
_CPP_CHAOS_SURFACE_RE = re.compile(
    r"\b(?:FPhysicsCommand|FBodyInstance|FPhysicsActorHandle|GetBodyInstance|AddImpulse"
    r"|SetAllBodiesSimulatePhysics|SetAllBodiesPhysicsBlendWeight"
    r"|AdvanceAndDispatch_External|PBDRigidsSolver\.h|PhysInterface_Chaos\.h)\b"
)
_CPP_CHAOS_NAMESPACE_RE = re.compile(r"\bChaos::")
_CPP_CHAOS_ALLOWED_PREFIXES: tuple[str, ...] = ("engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/",)
_CPP_CHAOS_ALLOWED_FILES = frozenset(
    {
        "engine/Plugins/UERLEngine/Source/UERLProvider/Public/UERLSlotCollisionPlan.h",
        "engine/Plugins/UERLEngine/Source/UERLProvider/Private/UERLSlotCollisionPlan.cpp",
        "engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerChaosStepper.cpp",
    }
)
_CPP_CHAOS_NAMESPACE_ALLOWED_PREFIXES: tuple[str, ...] = ("engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/",)
_CPP_CHAOS_NAMESPACE_ALLOWED_FILES = frozenset(
    {
        "engine/Plugins/UERLEngine/Source/UERLProvider/Private/UERLSlotCollisionPlan.cpp",
        "engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerChaosStepper.cpp",
    }
)
_CPP_ADVANCE_ALLOWED_FILES = frozenset(
    {
        "engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerChaosStepper.cpp",
        "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLChaosTestStepHelper.cpp",
    }
)
_CPP_ADVANCE_RE = re.compile(r"\bAdvanceAndDispatch_External\b")
_PY_BARE_TYPE_IGNORE_RE = re.compile(r"#\s*type:\s*ignore(?!\s*\[)")
_PY_TYPE_IGNORE_WITH_REASON_RE = re.compile(r"#\s*type:\s*ignore\s*\[[^\]]+\]\s*#\s*\S")
_PY_ANY_NOQA_RE = re.compile(r"#\s*(?:ruff:\s*)?noqa\b", re.IGNORECASE)
_PY_CAST_CALL_RE = re.compile(r"\bcast\(")
_PY_TYPE_IGNORE_RE = re.compile(r"#\s*type:\s*ignore\b")
_CPP_USING_NS_RE = re.compile(r"\busing\s+namespace\b")
_UE_REFLECT_MACRO_RE = re.compile(r"\b(UFUNCTION|UPROPERTY)\(([^)]*)\)", re.DOTALL)
_CPP_NNE_PUBLIC_RE = re.compile(r"NNERuntimeCPU\.h|NNEModelData\.h|UE::NNE::|\bINNERuntime\w*")
_CPP_UE_HOST_RE = re.compile(
    r"Engine/World\.h|GameFramework/|Components/SkeletalMeshComponent\.h|\b(?:UWorld|AActor|USkeletalMeshComponent)\b"
)
_UE_BP_EXPOSED_SPEC_RE = re.compile(
    r"\b(?:BlueprintCallable|BlueprintPure|BlueprintAssignable|EditAnywhere|VisibleAnywhere)\b"
)
_DEFAULT_MAX_CAST_PER_FILE = 4
_DEFAULT_MAX_TYPE_IGNORE_PER_FILE = 0
_LEGACY_ESCAPE_HATCH_CAPS: dict[str, tuple[int, int]] = {
    "src/kinegen/training/rsl_rl/debug_ppo.py": (4, 1),
    "src/kinegen/training/rsl_rl/fast_ppo.py": (4, 1),
    "src/kinegen/training/rsl_rl/offline_vecenv.py": (4, 1),
    "src/kinegen/training/rsl_rl/runner.py": (4, 1),
    "src/kinegen/training/rsl_rl/vecenv.py": (4, 1),
}


@dataclass(frozen=True, slots=True)
class BoundaryViolation:
    rule_id: str
    severity: Literal["error", "warning"]
    path: str
    line: int | None
    message: str
    remediation: str


@dataclass(frozen=True, slots=True)
class BoundaryReport:
    ok: bool
    rules_checked: tuple[str, ...]
    violations: tuple[BoundaryViolation, ...]


def _rel(root: Path, path: Path) -> str:
    try:
        return path.relative_to(root).as_posix()
    except ValueError:
        return path.as_posix()


def _strip_cpp_comments_preserving_lines(text: str) -> str:
    def _replace(match: re.Match[str]) -> str:
        return "\n" * match.group(0).count("\n")

    return _CPP_COMMENT_RE.sub(_replace, text)


def _direct_build_deps(build_cs: Path) -> set[str]:
    text = _strip_cpp_comments_preserving_lines(build_cs.read_text(encoding="utf-8-sig"))
    deps: set[str] = set()
    for block in _MODULE_DEP_RE.findall(text):
        deps.update(_STRING_RE.findall(block))
    deps.update(_SINGLE_ADD_RE.findall(text))
    return deps


def _find_build_cs(module: str, source_roots: tuple[Path, ...]) -> Path | None:
    for root in source_roots:
        candidate = root / module / f"{module}.Build.cs"
        if candidate.is_file():
            return candidate
    return None


def _dependency_closure(root_module: str, source_roots: tuple[Path, ...]) -> set[str]:
    seen: set[str] = set()
    stack = [root_module]
    while stack:
        module = stack.pop()
        if module in seen:
            continue
        seen.add(module)
        build_cs = _find_build_cs(module, source_roots)
        if build_cs is None:
            continue
        for dep in _direct_build_deps(build_cs):
            if dep not in seen:
                stack.append(dep)
    seen.discard(root_module)
    return seen


def _check_plugin_split(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_uplugin = repo_root / "engine/Plugins/UERLEngine/UERLEngine.uplugin"
    training_uplugin = repo_root / "engine/Plugins/UERLTraining/UERLTraining.uplugin"

    if not engine_uplugin.is_file():
        violations.append(
            BoundaryViolation(
                RULE_UE_PLUGIN_SPLIT,
                "error",
                _rel(repo_root, engine_uplugin),
                None,
                "Missing UERLEngine.uplugin descriptor.",
                "Restore engine/Plugins/UERLEngine/UERLEngine.uplugin.",
            )
        )
        return violations

    engine_data = json.loads(engine_uplugin.read_text(encoding="utf-8-sig"))
    engine_modules = {str(item["Name"]) for item in engine_data.get("Modules", [])}
    leaked_modules = sorted(engine_modules & ENGINE_FORBIDDEN_MODULES)
    if leaked_modules:
        violations.append(
            BoundaryViolation(
                RULE_UE_PLUGIN_SPLIT,
                "error",
                _rel(repo_root, engine_uplugin),
                None,
                f"UERLEngine.uplugin contains training modules: {leaked_modules}",
                "Keep training modules strictly inside UERLTraining.uplugin.",
            )
        )

    engine_plugins = {str(item["Name"]): bool(item.get("Enabled", False)) for item in engine_data.get("Plugins", [])}
    disallowed_plugins = sorted(set(engine_plugins) - ENGINE_ALLOWED_PLUGINS)
    if disallowed_plugins:
        allowed_list = ", ".join(sorted(ENGINE_ALLOWED_PLUGINS))
        violations.append(
            BoundaryViolation(
                RULE_UE_PLUGIN_SPLIT,
                "error",
                _rel(repo_root, engine_uplugin),
                None,
                f"UERLEngine.uplugin lists disallowed plugin dependencies: {disallowed_plugins}",
                f"UERLEngine.uplugin may depend only on allowlisted plugins ({allowed_list}).",
            )
        )
    if engine_plugins.get("NNERuntimeORT") is not True:
        violations.append(
            BoundaryViolation(
                RULE_UE_PLUGIN_SPLIT,
                "error",
                _rel(repo_root, engine_uplugin),
                None,
                "UERLEngine.uplugin must enable NNERuntimeORT.",
                'Enable {"Name": "NNERuntimeORT", "Enabled": true} in UERLEngine.uplugin.',
            )
        )

    if training_uplugin.is_file():
        training_data = json.loads(training_uplugin.read_text(encoding="utf-8-sig"))
        training_modules = {str(item["Name"]) for item in training_data.get("Modules", [])}
        if training_modules != ENGINE_FORBIDDEN_MODULES:
            violations.append(
                BoundaryViolation(
                    RULE_UE_PLUGIN_SPLIT,
                    "error",
                    _rel(repo_root, training_uplugin),
                    None,
                    f"UERLTraining.uplugin modules {sorted(training_modules)} != {sorted(ENGINE_FORBIDDEN_MODULES)}",
                    "Keep UERLTraining.uplugin scoped to UERLTerrain, UERLTransport, and UERLWorker.",
                )
            )
    return violations


def _check_build_closure(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_source = repo_root / "engine/Plugins/UERLEngine/Source"
    training_source = repo_root / "engine/Plugins/UERLTraining/Source"
    source_roots = (engine_source, training_source)

    if engine_source.is_dir():
        for module_dir in sorted(p for p in engine_source.iterdir() if p.is_dir()):
            module = module_dir.name
            build_cs = module_dir / f"{module}.Build.cs"
            if not build_cs.is_file():
                continue
            closure = _dependency_closure(module, source_roots)
            forbidden = EDITOR_FORBIDDEN_DEPS if module.endswith("Editor") else RUNTIME_FORBIDDEN_DEPS
            leaked = sorted(closure & forbidden)
            if leaked:
                violations.append(
                    BoundaryViolation(
                        RULE_UE_BUILD_CLOSURE,
                        "error",
                        _rel(repo_root, build_cs),
                        None,
                        f"{module} dependency closure includes forbidden modules: {leaked}",
                        "Remove reverse dependencies on UERLTraining, Sockets/Networking, Editor/UnrealEd modules, "
                        "or direct NNERuntimeORT link deps (use NNE + UERLEngine.uplugin).",
                    )
                )

    terrain_build = training_source / "UERLTerrain/UERLTerrain.Build.cs"
    if terrain_build.is_file():
        leaked = sorted(_dependency_closure("UERLTerrain", source_roots) & TERRAIN_FORBIDDEN_DEPS)
        if leaked:
            violations.append(
                BoundaryViolation(
                    RULE_UE_BUILD_CLOSURE,
                    "error",
                    _rel(repo_root, terrain_build),
                    None,
                    f"UERLTerrain dependency closure includes forbidden modules: {leaked}",
                    "Keep UERLTerrain independent of Worker, Provider, Transport, UnrealEd, and NNERuntimeORT.",
                )
            )
    return violations


def _is_cpp_test_file(path: Path) -> bool:
    if any(part == "Tests" for part in path.parts):
        return True
    return path.stem.endswith("Tests") or path.stem.endswith("TestSupport")


def _check_cpp_robot_hardcode(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_source = repo_root / "engine/Plugins/UERLEngine/Source"
    if not engine_source.is_dir():
        return violations

    cpp_files = sorted(p for p in engine_source.rglob("*") if p.is_file() and p.suffix.lower() in {".h", ".cpp"})
    for path in cpp_files:
        if _is_cpp_test_file(path):
            continue
        cleaned = _strip_cpp_comments_preserving_lines(path.read_text(encoding="utf-8-sig"))
        for line_no, line in enumerate(cleaned.splitlines(), 1):
            robot_match = _CPP_ROBOT_LITERAL_RE.search(line)
            if robot_match:
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_ROBOT_HARDCODE,
                        "error",
                        _rel(repo_root, path),
                        line_no,
                        f"Robot-specific identifier '{robot_match.group(0)}' found in UERLEngine C++.",
                        "Keep UERLEngine robot-agnostic; drive robot identity via UE assets and policy plans.",
                    )
                )
            training_match = _CPP_TRAINING_REF_RE.search(line)
            if training_match:
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_ROBOT_HARDCODE,
                        "error",
                        _rel(repo_root, path),
                        line_no,
                        f"Reverse training reference '{training_match.group(0)}' found in UERLEngine C++.",
                        "UERLEngine must never reference UERLTraining modules or headers.",
                    )
                )
    return violations


def _check_plugin_game_refs(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_content = repo_root / "engine/Plugins/UERLEngine/Content"
    if not engine_content.is_dir():
        return violations

    asset_files = sorted(
        p for p in engine_content.rglob("*") if p.is_file() and p.suffix.lower() in {".uasset", ".umap"}
    )
    for path in asset_files:
        rel = _rel(repo_root, path)
        data = path.read_bytes()
        if data.startswith(_LFS_POINTER_PREFIX):
            violations.append(
                BoundaryViolation(
                    RULE_PLUGIN_GAME_REF,
                    "warning",
                    rel,
                    None,
                    "Plugin content asset is an unpulled Git LFS pointer.",
                    "Run 'git lfs pull' before validating or packaging UERLEngine plugin content.",
                )
            )
            continue
        if len(data) < 4 or data[:4] != _UE_ASSET_MAGIC:
            continue
        refs: set[str] = set()
        for match in _PLUGIN_FORBIDDEN_REF_ASCII_RE.finditer(data):
            refs.add(match.group(0).decode("ascii", errors="ignore"))
        for match in _PLUGIN_FORBIDDEN_REF_UTF16_RE.finditer(data):
            refs.add(match.group(0).decode("utf-16-le", errors="ignore"))
        for ref in sorted(refs):
            violations.append(
                BoundaryViolation(
                    RULE_PLUGIN_GAME_REF,
                    "error",
                    rel,
                    None,
                    f"Self-contained UERLEngine content references external package '{ref}'.",
                    "Keep all UERLEngine plugin content self-contained under /UERLEngine/ "
                    "with zero /Game/ or /UERLTraining/ refs.",
                )
            )
    return violations


def _imported_modules(path: Path) -> list[tuple[int, str]]:
    tree = ast.parse(path.read_text(encoding="utf-8-sig"), filename=str(path))
    imports: list[tuple[int, str]] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                imports.append((node.lineno, alias.name))
        elif isinstance(node, ast.ImportFrom) and node.level == 0:
            module = node.module or ""
            if module:
                imports.append((node.lineno, module))
            if module == "kinegen":
                for alias in node.names:
                    imports.append((node.lineno, f"kinegen.{alias.name}"))
    return imports


def _check_python_package_direction(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    rules: tuple[tuple[Path, tuple[str, ...], str], ...] = (
        (
            repo_root / "src/kinegen/policy",
            ("kinegen.training",),
            "kinegen.policy must not import kinegen.training.",
        ),
        (
            repo_root / "src/kinegen/core/mdp",
            ("kinegen.tasks",),
            "kinegen.core.mdp must not import concrete kinegen.tasks.",
        ),
        (
            repo_root / "src/kinegen/core",
            ("kinegen.cli",),
            "kinegen.core must not import kinegen.cli.",
        ),
    )
    for package_root, forbidden_prefixes, remediation in rules:
        if not package_root.is_dir():
            continue
        for py_file in sorted(package_root.rglob("*.py")):
            for line_no, imported in _imported_modules(py_file):
                if any(imported == prefix or imported.startswith(f"{prefix}.") for prefix in forbidden_prefixes):
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_PACKAGE_DIRECTION,
                            "error",
                            _rel(repo_root, py_file),
                            line_no,
                            f"Forbidden import '{imported}'.",
                            remediation,
                        )
                    )
    kinegen_root = repo_root / "src/kinegen"
    if kinegen_root.is_dir():
        for py_file in sorted(kinegen_root.rglob("*.py")):
            rel = _rel(repo_root, py_file)
            if rel.startswith("src/kinegen/training/rsl_rl/"):
                continue
            for line_no, imported in _imported_modules(py_file):
                if imported == "rsl_rl" or imported.startswith("rsl_rl."):
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_PACKAGE_DIRECTION,
                            "error",
                            rel,
                            line_no,
                            f"Forbidden direct rsl_rl import '{imported}'.",
                            "Confine direct rsl_rl imports to src/kinegen/training/rsl_rl/.",
                        )
                    )
    return violations


def _check_stale_surface_ban(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    for path in sorted(repo_root.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in _STALE_SCAN_SUFFIXES:
            continue
        rel = _rel(repo_root, path)
        if rel in _STALE_SCAN_SKIP_FILES:
            continue
        if any(part in _STALE_SCAN_SKIP_DIRS for part in Path(rel).parts):
            continue
        try:
            text = path.read_text(encoding="utf-8-sig")
        except UnicodeDecodeError:
            continue
        for line_no, line in enumerate(text.splitlines(), 1):
            match = _STALE_SURFACE_RE.search(line)
            if match:
                violations.append(
                    BoundaryViolation(
                        RULE_STALE_SURFACE_BAN,
                        "error",
                        rel,
                        line_no,
                        f"Retired pre-v0.1 surface token '{match.group(0)}' found.",
                        "Use current interfaces (.onnx, kinegen deploy/diagnose); remove legacy references.",
                    )
                )
    return violations


def _python_registered_operators(operators_py: Path) -> set[str]:
    tree = ast.parse(operators_py.read_text(encoding="utf-8-sig"), filename=str(operators_py))
    names: set[str] = set()
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        func = node.func
        is_register = (isinstance(func, ast.Name) and func.id == "register_operator") or (
            isinstance(func, ast.Attribute) and func.attr == "register_operator"
        )
        if not is_register or not node.args:
            continue
        spec_arg = node.args[0]
        if not isinstance(spec_arg, ast.Call):
            continue
        for kw in spec_arg.keywords:
            if kw.arg == "name" and isinstance(kw.value, ast.Constant) and isinstance(kw.value.value, str):
                names.add(kw.value.value)
        if spec_arg.args and isinstance(spec_arg.args[0], ast.Constant) and isinstance(spec_arg.args[0].value, str):
            names.add(spec_arg.args[0].value)
    return names


def _cpp_registered_operators(operators_cpp: Path) -> set[str]:
    cleaned = _strip_cpp_comments_preserving_lines(operators_cpp.read_text(encoding="utf-8-sig"))
    var_to_name: dict[str, str] = {}
    for match in _CPP_OP_NAME_ASSIGN_RE.finditer(cleaned):
        var_to_name[match.group(1)] = match.group(2)
    registered: set[str] = set()
    for match in _CPP_OP_REGISTER_RE.finditer(cleaned):
        var_name = match.group(1)
        if var_name in var_to_name:
            registered.add(var_to_name[var_name])
    return registered


def _collect_json_ops(payload: object, out: set[str]) -> None:
    if isinstance(payload, dict):
        op_val = payload.get("op")
        if isinstance(op_val, str):
            out.add(op_val)
        for value in payload.values():
            _collect_json_ops(value, out)
    elif isinstance(payload, list):
        for item in payload:
            _collect_json_ops(item, out)


def _parity_covered_operators(cases_root: Path) -> set[str]:
    covered: set[str] = set()
    if not cases_root.is_dir():
        return covered
    for path in sorted(cases_root.rglob("*.json")):
        if path.name.endswith(".expected.json"):
            continue
        try:
            payload = json.loads(path.read_text(encoding="utf-8-sig"))
        except (OSError, json.JSONDecodeError):
            continue
        _collect_json_ops(payload, covered)
    return covered


def _check_operator_registry_parity(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    py_path = repo_root / "src/kinegen/core/mdp/operators.py"
    cpp_path = repo_root / "engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyOperators.cpp"
    cases_root = repo_root / "tests/parity/cases"

    if not py_path.is_file() and not cpp_path.is_file():
        return violations
    if not py_path.is_file():
        violations.append(
            BoundaryViolation(
                RULE_OPERATOR_REGISTRY_PARITY,
                "error",
                _rel(repo_root, py_path),
                None,
                "Missing Python operator registry while C++ UERLPolicyOperators.cpp exists.",
                "Restore src/kinegen/core/mdp/operators.py or keep Python/C++ operator sets aligned.",
            )
        )
        return violations
    if not cpp_path.is_file():
        violations.append(
            BoundaryViolation(
                RULE_OPERATOR_REGISTRY_PARITY,
                "error",
                _rel(repo_root, cpp_path),
                None,
                "Missing C++ operator registry while Python operators.py exists.",
                "Restore UERLPolicyOperators.cpp or keep Python/C++ operator sets aligned.",
            )
        )
        return violations

    py_ops = _python_registered_operators(py_path)
    cpp_ops = _cpp_registered_operators(cpp_path)
    for op in sorted(py_ops - cpp_ops):
        violations.append(
            BoundaryViolation(
                RULE_OPERATOR_REGISTRY_PARITY,
                "error",
                _rel(repo_root, cpp_path),
                None,
                f"Operator '{op}' is registered in Python but missing in C++ UERLPolicyOperators.cpp.",
                f"Register '{op}' via RegisterPlanOperator in UERLPolicyOperators.cpp.",
            )
        )
    for op in sorted(cpp_ops - py_ops):
        violations.append(
            BoundaryViolation(
                RULE_OPERATOR_REGISTRY_PARITY,
                "error",
                _rel(repo_root, py_path),
                None,
                f"Operator '{op}' is registered in C++ but missing in Python operators.py.",
                f"Register '{op}' via register_operator in src/kinegen/core/mdp/operators.py.",
            )
        )

    if cases_root.is_dir():
        covered = _parity_covered_operators(cases_root)
        for op in sorted((py_ops | cpp_ops) - covered):
            violations.append(
                BoundaryViolation(
                    RULE_OPERATOR_REGISTRY_PARITY,
                    "error",
                    _rel(repo_root, cases_root),
                    None,
                    f"Registered operator '{op}' has no JSON parity fixture under tests/parity/cases/.",
                    f'Add an independently reviewed parity case referencing "op": "{op}" '
                    f"under tests/parity/cases/{op}/.",
                )
            )
    return violations


def _is_chaos_surface_allowed(rel_path: str) -> bool:
    if rel_path in _CPP_CHAOS_ALLOWED_FILES:
        return True
    return any(rel_path.startswith(prefix) for prefix in _CPP_CHAOS_ALLOWED_PREFIXES)


def _is_chaos_namespace_allowed(rel_path: str) -> bool:
    if rel_path in _CPP_CHAOS_NAMESPACE_ALLOWED_FILES:
        return True
    return any(rel_path.startswith(prefix) for prefix in _CPP_CHAOS_NAMESPACE_ALLOWED_PREFIXES)


def _check_cpp_chaos_confinement(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    plugin_sources = (
        repo_root / "engine/Plugins/UERLEngine/Source",
        repo_root / "engine/Plugins/UERLTraining/Source",
    )
    cpp_files = sorted(
        p
        for src_root in plugin_sources
        if src_root.is_dir()
        for p in src_root.rglob("*")
        if p.is_file() and p.suffix.lower() in {".h", ".cpp"}
    )
    for path in cpp_files:
        if _is_cpp_test_file(path):
            continue
        rel = _rel(repo_root, path)
        allow_surface = _is_chaos_surface_allowed(rel)
        allow_namespace = _is_chaos_namespace_allowed(rel)
        allow_advance = rel in _CPP_ADVANCE_ALLOWED_FILES
        if allow_surface and allow_namespace and allow_advance:
            continue
        cleaned = _strip_cpp_comments_preserving_lines(path.read_text(encoding="utf-8-sig"))
        for line_no, line in enumerate(cleaned.splitlines(), 1):
            if not allow_advance and _CPP_ADVANCE_RE.search(line):
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_CHAOS_CONFINEMENT,
                        "error",
                        rel,
                        line_no,
                        "Direct 'AdvanceAndDispatch_External' is confined to UERLWorkerChaosStepper.cpp.",
                        "Keep world solver stepping out of UERLEngine; use UERLWorkerChaosStepper in UERLTraining.",
                    )
                )
                continue
            if not allow_namespace:
                ns_match = _CPP_CHAOS_NAMESPACE_RE.search(line)
                if ns_match:
                    violations.append(
                        BoundaryViolation(
                            RULE_CPP_CHAOS_CONFINEMENT,
                            "error",
                            rel,
                            line_no,
                            "Direct 'Chaos::' API used outside UERLRobot/Private/Chaos/.",
                            "Confine direct Chaos:: types and solver calls to UERLRobot/Private/Chaos/ "
                            "and expose a backend-agnostic helper.",
                        )
                    )
                    continue
            if not allow_surface:
                match = _CPP_CHAOS_SURFACE_RE.search(line)
                if match:
                    violations.append(
                        BoundaryViolation(
                            RULE_CPP_CHAOS_CONFINEMENT,
                            "error",
                            rel,
                            line_no,
                            f"Low-level physics API '{match.group(0)}' used outside confined robot-physics layer.",
                            "Confine direct BodyInstance/FPhysicsCommand/SetAllBodies* calls to UERLRobot/Private "
                            "(or UERLSlotCollisionPlan.cpp) and expose a safe higher-level interface.",
                        )
                    )
    return violations


def _check_py_escape_hatch_budget(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    for base in ("src", "scripts"):
        root_dir = repo_root / base
        if not root_dir.is_dir():
            continue
        for py_file in sorted(root_dir.rglob("*.py")):
            rel = _rel(repo_root, py_file)
            if rel == "scripts/checks/check_arch_boundaries.py":
                continue
            content = py_file.read_text(encoding="utf-8-sig")
            for line_no, line in enumerate(content.splitlines(), 1):
                if _PY_BARE_TYPE_IGNORE_RE.search(line):
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_ESCAPE_HATCH_BUDGET,
                            "error",
                            rel,
                            line_no,
                            "Bare '# type: ignore' without an explicit mypy error code is forbidden.",
                            "Fix the underlying type mismatch or narrow to '# type: ignore[<code>]  # <reason>'.",
                        )
                    )
                elif _PY_TYPE_IGNORE_RE.search(line) and not _PY_TYPE_IGNORE_WITH_REASON_RE.search(line):
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_ESCAPE_HATCH_BUDGET,
                            "error",
                            rel,
                            line_no,
                            "'# type: ignore[...]' in src/ and scripts/ requires an inline reason comment.",
                            "Fix the root cause instead, or document why suppression is unavoidable as "
                            "'# type: ignore[<code>]  # <reason>'.",
                        )
                    )
                if _PY_ANY_NOQA_RE.search(line):
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_ESCAPE_HATCH_BUDGET,
                            "error",
                            rel,
                            line_no,
                            "Inline '# noqa' / '# ruff: noqa' suppression is forbidden in src/ and scripts/.",
                            "Fix the root cause or package/entrypoint setup; if an entrypoint side effect is "
                            "truly unavoidable, centralize it in pyproject.toml [tool.ruff.lint.per-file-ignores] "
                            "with a justifying comment.",
                        )
                    )
            max_cast, max_ti = _LEGACY_ESCAPE_HATCH_CAPS.get(
                rel, (_DEFAULT_MAX_CAST_PER_FILE, _DEFAULT_MAX_TYPE_IGNORE_PER_FILE)
            )
            for pattern, cap, label, remediation in (
                (
                    _PY_CAST_CALL_RE,
                    max_cast,
                    "cast() calls",
                    "Replace typing.cast() with typed decoders, TypeGuard, or narrow helper functions.",
                ),
                (
                    _PY_TYPE_IGNORE_RE,
                    max_ti,
                    "'# type: ignore' comments",
                    "Resolve type errors in data structures instead of adding '# type: ignore' escape hatches.",
                ),
            ):
                count = len(pattern.findall(content))
                if count > cap:
                    violations.append(
                        BoundaryViolation(
                            RULE_PY_ESCAPE_HATCH_BUDGET,
                            "error",
                            rel,
                            None,
                            f"File has {count} {label} (budget: {cap}).",
                            remediation,
                        )
                    )
    return violations


def _check_cpp_header_hygiene(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    plugins_root = repo_root / "engine/Plugins"
    if not plugins_root.is_dir():
        return violations

    for header in sorted(plugins_root.rglob("*.h")):
        if not header.is_file() or _is_cpp_test_file(header):
            continue
        rel = _rel(repo_root, header)
        cleaned = _strip_cpp_comments_preserving_lines(header.read_text(encoding="utf-8-sig"))
        if "#pragma once" not in cleaned:
            violations.append(
                BoundaryViolation(
                    RULE_CPP_HEADER_HYGIENE,
                    "error",
                    rel,
                    1,
                    "C++ header is missing '#pragma once'.",
                    "Add '#pragma once' at the top of every plugin header.",
                )
            )
        for line_no, line in enumerate(cleaned.splitlines(), 1):
            if _CPP_USING_NS_RE.search(line):
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_HEADER_HYGIENE,
                        "error",
                        rel,
                        line_no,
                        "'using namespace' directive is forbidden in C++ headers.",
                        "Qualify symbols explicitly in headers and keep 'using namespace' out of .h files.",
                    )
                )
    return violations


def _check_ue_blueprint_abi_hygiene(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_source = repo_root / "engine/Plugins/UERLEngine/Source"
    if not engine_source.is_dir():
        return violations

    for header in sorted(engine_source.glob("*/Public/**/*.h")):
        if not header.is_file() or _is_cpp_test_file(header):
            continue
        rel = _rel(repo_root, header)
        cleaned = _strip_cpp_comments_preserving_lines(header.read_text(encoding="utf-8-sig"))
        for match in _UE_REFLECT_MACRO_RE.finditer(cleaned):
            macro_kind, spec = match.group(1), match.group(2)
            if _UE_BP_EXPOSED_SPEC_RE.search(spec) and "Category" not in spec:
                line_no = cleaned.count("\n", 0, match.start()) + 1
                violations.append(
                    BoundaryViolation(
                        RULE_UE_BLUEPRINT_ABI_HYGIENE,
                        "error",
                        rel,
                        line_no,
                        f"Blueprint/Editor-exposed {macro_kind} is missing 'Category=...'.",
                        f'Add Category="KineGen|..." inside {macro_kind}(...) for Blueprint discoverability.',
                    )
                )
    return violations


def _check_cpp_nne_confinement(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    engine_source = repo_root / "engine/Plugins/UERLEngine/Source"
    if not engine_source.is_dir():
        return violations

    for header in sorted(engine_source.glob("*/Public/**/*.h")):
        if not header.is_file() or _is_cpp_test_file(header):
            continue
        rel = _rel(repo_root, header)
        cleaned = _strip_cpp_comments_preserving_lines(header.read_text(encoding="utf-8-sig"))
        for line_no, line in enumerate(cleaned.splitlines(), 1):
            match = _CPP_NNE_PUBLIC_RE.search(line)
            if match:
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_NNE_CONFINEMENT,
                        "error",
                        rel,
                        line_no,
                        f"Concrete NNE symbol '{match.group(0)}' leaked into Public header.",
                        "Hide UE::NNE types in Private/ behind IUERLInferenceBackend.",
                    )
                )
    return violations


def _check_cpp_policy_core_confinement(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    policy_src = repo_root / "engine/Plugins/UERLEngine/Source/UERLPolicy"
    if not policy_src.is_dir():
        return violations

    for path in sorted(policy_src.rglob("UERLPolicyCore.*")):
        if not path.is_file() or _is_cpp_test_file(path):
            continue
        rel = _rel(repo_root, path)
        cleaned = _strip_cpp_comments_preserving_lines(path.read_text(encoding="utf-8-sig"))
        for line_no, line in enumerate(cleaned.splitlines(), 1):
            match = _CPP_UE_HOST_RE.search(line)
            if match:
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_POLICY_CORE_CONFINEMENT,
                        "error",
                        rel,
                        line_no,
                        f"UE host symbol '{match.group(0)}' leaked into UERLPolicyCore.",
                        "Keep UERLPolicyCore free of UWorld/AActor/USkeletalMeshComponent dependencies.",
                    )
                )
    return violations


_CPP_AUTOMATION_TEST_RE = re.compile(
    r'IMPLEMENT_(?:CUSTOM_)?(?:SIMPLE|COMPLEX)_AUTOMATION_TEST\s*\(\s*\w+(?:\s*,\s*\w+)?\s*,\s*"([^"]+)"',
    re.DOTALL,
)
_CPP_TEST_TIER_TO_FOLDER: dict[str, str] = {
    "Unit": "Unit",
    "Integration": "Integration",
    "E2E": "E2E",
    "Harness": "E2E",
}


def _cpp_test_tier_folder(rel_parts: tuple[str, ...]) -> tuple[bool, str | None]:
    for idx in range(len(rel_parts) - 1):
        if rel_parts[idx] == "Private" and rel_parts[idx + 1] == "Tests":
            folder = rel_parts[idx + 2] if idx + 2 < len(rel_parts) - 1 else None
            return True, folder
    return False, None


def _check_cpp_test_layout_parity(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    plugins_root = repo_root / "engine/Plugins"
    if not plugins_root.is_dir():
        return violations

    for path in sorted(plugins_root.rglob("Private/**/*.cpp")):
        if not path.is_file():
            continue
        rel = _rel(repo_root, path)
        in_tests_dir, folder = _cpp_test_tier_folder(path.relative_to(plugins_root).parts)
        cleaned = _strip_cpp_comments_preserving_lines(path.read_text(encoding="utf-8-sig"))
        for match in _CPP_AUTOMATION_TEST_RE.finditer(cleaned):
            tag = match.group(1)
            line_no = cleaned.count("\n", 0, match.start()) + 1
            tag_parts = tag.split(".")
            tier = tag_parts[1] if len(tag_parts) > 1 else ""
            expected_folder = _CPP_TEST_TIER_TO_FOLDER.get(tier)
            if len(tag_parts) < 4 or tag_parts[0] != "UERL" or expected_folder is None:
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_TEST_LAYOUT_PARITY,
                        "error",
                        rel,
                        line_no,
                        (
                            f"Automation test '{tag}' does not match "
                            "UERL.{Unit|Integration|E2E|Harness}.<Domain>.<Case>."
                        ),
                        "Name tests as UERL.{Unit|Integration|E2E|Harness}.<Domain>.<Case>.",
                    )
                )
            elif not in_tests_dir or folder != expected_folder:
                actual_dir = (
                    f"Private/Tests/{folder}/"
                    if (in_tests_dir and folder)
                    else ("Private/Tests/" if in_tests_dir else "Private/ (outside Private/Tests/)")
                )
                violations.append(
                    BoundaryViolation(
                        RULE_CPP_TEST_LAYOUT_PARITY,
                        "error",
                        rel,
                        line_no,
                        (
                            f"Automation test '{tag}' (tier '{tier}') is under {actual_dir}; "
                            f"expected Private/Tests/{expected_folder}/."
                        ),
                        (
                            f"Move test into Private/Tests/{expected_folder}/ "
                            "or update its tier tag to match its execution tier."
                        ),
                    )
                )
    return violations


def run_boundary_checks(
    repo_root: Path = REPO_ROOT,
    *,
    only_rules: frozenset[str] | None = None,
) -> BoundaryReport:

    selected = tuple(rule for rule in ALL_RULES if only_rules is None or rule in only_rules)
    violations: list[BoundaryViolation] = []
    dispatch = {
        RULE_UE_PLUGIN_SPLIT: _check_plugin_split,
        RULE_UE_BUILD_CLOSURE: _check_build_closure,
        RULE_CPP_ROBOT_HARDCODE: _check_cpp_robot_hardcode,
        RULE_PLUGIN_GAME_REF: _check_plugin_game_refs,
        RULE_PY_PACKAGE_DIRECTION: _check_python_package_direction,
        RULE_STALE_SURFACE_BAN: _check_stale_surface_ban,
        RULE_OPERATOR_REGISTRY_PARITY: _check_operator_registry_parity,
        RULE_CPP_CHAOS_CONFINEMENT: _check_cpp_chaos_confinement,
        RULE_PY_ESCAPE_HATCH_BUDGET: _check_py_escape_hatch_budget,
        RULE_CPP_HEADER_HYGIENE: _check_cpp_header_hygiene,
        RULE_UE_BLUEPRINT_ABI_HYGIENE: _check_ue_blueprint_abi_hygiene,
        RULE_CPP_NNE_CONFINEMENT: _check_cpp_nne_confinement,
        RULE_CPP_POLICY_CORE_CONFINEMENT: _check_cpp_policy_core_confinement,
        RULE_CPP_TEST_LAYOUT_PARITY: _check_cpp_test_layout_parity,
    }
    for rule in selected:
        violations.extend(dispatch[rule](repo_root))
    has_errors = any(item.severity == "error" for item in violations)
    return BoundaryReport(ok=not has_errors, rules_checked=selected, violations=tuple(violations))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=REPO_ROOT, help="Repository root to inspect.")
    parser.add_argument(
        "--rule",
        action="append",
        choices=ALL_RULES,
        dest="rules",
        help="Run only the specified rule(s).",
    )
    parser.add_argument("--json", action="store_true", help="Emit JSON report.")
    parser.add_argument("--strict", action="store_true", help="Treat warnings as failures.")
    args = parser.parse_args(argv)

    only_rules = frozenset(args.rules) if args.rules else None
    report = run_boundary_checks(args.root.resolve(), only_rules=only_rules)
    failed = not report.ok or (args.strict and bool(report.violations))

    if args.json:
        print(json.dumps({**asdict(report), "ok": not failed}, indent=2, ensure_ascii=False))
    else:
        for item in report.violations:
            loc = f"{item.path}:{item.line}" if item.line is not None else item.path
            print(f"[{item.severity.upper()}] {item.rule_id} {loc}: {item.message}")
            print(f"  fix: {item.remediation}")
        status = "FAIL" if failed else "PASS"
        print(f"[{status}] Checked {len(report.rules_checked)} boundary rules; {len(report.violations)} violation(s).")
    return 1 if failed else 0
