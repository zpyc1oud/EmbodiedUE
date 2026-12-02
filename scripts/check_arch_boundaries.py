"""Static architectural boundary gate for EmbodiedUE.

Checks run locally (pre-commit) and in CI without Unreal Engine:
  - UE_PLUGIN_SPLIT: UERLEngine vs UERLTraining plugin module & plugin boundaries.
  - UE_BUILD_CLOSURE: Transitive Build.cs dependency direction.
  - CPP_ROBOT_HARDCODE: Ban robot-specific hardcoding and training back-refs in UERLEngine C++.
  - PY_PACKAGE_DIRECTION: Enforce Python package dependency direction via AST.
  - STALE_SURFACE_BAN: Reject retired pre-v0.1 formats, scripts, and flags.
"""

from __future__ import annotations

import argparse
import ast
import json
import re
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Literal

REPO_ROOT = Path(__file__).resolve().parents[1]

RULE_UE_PLUGIN_SPLIT = "UE_PLUGIN_SPLIT"
RULE_UE_BUILD_CLOSURE = "UE_BUILD_CLOSURE"
RULE_CPP_ROBOT_HARDCODE = "CPP_ROBOT_HARDCODE"
RULE_PLUGIN_GAME_REF = "PLUGIN_GAME_REF"
RULE_PY_PACKAGE_DIRECTION = "PY_PACKAGE_DIRECTION"
RULE_STALE_SURFACE_BAN = "STALE_SURFACE_BAN"

ALL_RULES: tuple[str, ...] = (
    RULE_UE_PLUGIN_SPLIT,
    RULE_UE_BUILD_CLOSURE,
    RULE_CPP_ROBOT_HARDCODE,
    RULE_PLUGIN_GAME_REF,
    RULE_PY_PACKAGE_DIRECTION,
    RULE_STALE_SURFACE_BAN,
)

ENGINE_FORBIDDEN_PLUGINS = frozenset(
    {"UERLTraining", "ProceduralMeshComponent", "AIModule", "StateTreeModule"}
)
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
    }
)
EDITOR_FORBIDDEN_DEPS = frozenset(
    {"UERLWorker", "UERLTransport", "UERLTerrain", "Sockets", "Networking"}
)
TERRAIN_FORBIDDEN_DEPS = frozenset(
    {"UERLWorker", "UERLProvider", "UERLTransport", "Sockets", "Networking"}
)

_MODULE_DEP_RE = re.compile(
    r"(?:Public|Private)DependencyModuleNames\.Add(?:Range)?\((.*?)\)\s*;",
    re.DOTALL,
)
_STRING_RE = re.compile(r'"([^"]+)"')
_SINGLE_ADD_RE = re.compile(
    r'(?:Public|Private)DependencyModuleNames\.Add\(\s*"([^"]+)"\s*\)'
)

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
    }
)
_STALE_SCAN_SKIP_FILES = frozenset(
    {"CHANGELOG.md", "scripts/check_arch_boundaries.py", "tests/tooling/test_arch_boundaries.py"}
)


@dataclass(frozen=True, slots=True)
class BoundaryViolation:
    """One actionable architectural boundary violation."""

    rule_id: str
    severity: Literal["error", "warning"]
    path: str
    line: int | None
    message: str
    remediation: str


@dataclass(frozen=True, slots=True)
class BoundaryReport:
    """Structured result of running architectural boundary checks."""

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
    text = build_cs.read_text(encoding="utf-8-sig")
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

    engine_plugins = {
        str(item["Name"]): bool(item.get("Enabled", False))
        for item in engine_data.get("Plugins", [])
    }
    leaked_plugins = sorted(set(engine_plugins) & ENGINE_FORBIDDEN_PLUGINS)
    if leaked_plugins:
        violations.append(
            BoundaryViolation(
                RULE_UE_PLUGIN_SPLIT,
                "error",
                _rel(repo_root, engine_uplugin),
                None,
                f"UERLEngine.uplugin lists forbidden plugin dependencies: {leaked_plugins}",
                "UERLEngine may depend only on NNERuntimeORT.",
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
                    f"UERLTraining.uplugin modules {sorted(training_modules)} != "
                    f"{sorted(ENGINE_FORBIDDEN_MODULES)}",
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
                        "Remove reverse dependencies on UERLTraining, Sockets/Networking, or Editor modules.",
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
                    "Keep UERLTerrain independent of Worker, Provider, and Transport.",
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

    cpp_files = sorted(
        p for p in engine_source.rglob("*") if p.is_file() and p.suffix.lower() in {".h", ".cpp"}
    )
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
        elif isinstance(node, ast.ImportFrom):
            module = node.module or ""
            if module:
                imports.append((node.lineno, module))
            if module == "uerl":
                for alias in node.names:
                    imports.append((node.lineno, f"uerl.{alias.name}"))
    return imports


def _check_python_package_direction(repo_root: Path) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    rules: tuple[tuple[Path, tuple[str, ...], str], ...] = (
        (
            repo_root / "src/uerl/policy",
            ("uerl.training",),
            "uerl.policy must not import uerl.training.",
        ),
        (
            repo_root / "src/uerl/core/mdp",
            ("uerl.tasks",),
            "uerl.core.mdp must not import concrete uerl.tasks.",
        ),
        (
            repo_root / "src/uerl/core",
            ("uerl.cli",),
            "uerl.core must not import uerl.cli.",
        ),
    )
    for package_root, forbidden_prefixes, remediation in rules:
        if not package_root.is_dir():
            continue
        for py_file in sorted(package_root.rglob("*.py")):
            for line_no, imported in _imported_modules(py_file):
                if any(
                    imported == prefix or imported.startswith(f"{prefix}.")
                    for prefix in forbidden_prefixes
                ):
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
                        "Use current v0.1 interfaces (.uerlpol, uerl deploy, uerl diagnose) "
                        "and remove legacy references.",
                    )
                )
    return violations


def run_boundary_checks(
    repo_root: Path = REPO_ROOT,
    *,
    only_rules: frozenset[str] | None = None,
) -> BoundaryReport:
    """Execute selected architectural boundary rules against ``repo_root``."""

    selected = tuple(rule for rule in ALL_RULES if only_rules is None or rule in only_rules)
    violations: list[BoundaryViolation] = []
    dispatch = {
        RULE_UE_PLUGIN_SPLIT: _check_plugin_split,
        RULE_UE_BUILD_CLOSURE: _check_build_closure,
        RULE_CPP_ROBOT_HARDCODE: _check_cpp_robot_hardcode,
        RULE_PLUGIN_GAME_REF: _check_plugin_game_refs,
        RULE_PY_PACKAGE_DIRECTION: _check_python_package_direction,
        RULE_STALE_SURFACE_BAN: _check_stale_surface_ban,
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
        print(json.dumps(asdict(report), indent=2, ensure_ascii=False))
    else:
        for item in report.violations:
            loc = f"{item.path}:{item.line}" if item.line is not None else item.path
            print(f"[{item.severity.upper()}] {item.rule_id} {loc}: {item.message}")
            print(f"  fix: {item.remediation}")
        status = "FAIL" if failed else "PASS"
        print(
            f"[{status}] Checked {len(report.rules_checked)} boundary rules; "
            f"{len(report.violations)} violation(s)."
        )
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
