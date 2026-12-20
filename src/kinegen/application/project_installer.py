"""Install UERLEngine runtime and optional demo assets into a UE project."""

from __future__ import annotations

import difflib
import json
import math
import os
import re
import shutil
import stat
import tempfile
from collections.abc import Iterator, Mapping
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING, Any, Literal, cast

if TYPE_CHECKING:
    from kinegen.policy.artifact import ArtifactTiming


class InstallError(Exception):
    """User-facing failure while installing into a target project."""


PLUGIN_NAME = "UERLEngine"
REQUIRED_PLUGINS = ("UERLEngine", "NNERuntimeORT")
PLUGIN_COPY_IGNORE = {"Binaries", "Intermediate", "Saved", "DerivedDataCache", ".vs"}
DEMO_ROBOT_ASSETS = ("SK_PhantomX.uasset", "SK_PhantomX_Skeleton.uasset", "PA_PhantomX.uasset")
PHYSICS_SECTION = "[/Script/Engine.PhysicsSettings]"
PHYSICS_BOOLS = {
    "bTickPhysicsAsync": "False",
    "bSubstepping": "True",
    "bSubsteppingAsync": "False",
}
DEFAULT_MAX_SUBSTEP_DELTA = 0.005
DEFAULT_MAX_SUBSTEPS = 7
DEFAULT_MAX_PHYSICS_DELTA = "0.033333"
_UE_DEFAULT_SUBSTEP_DT = 1.0 / 60.0
_UE_DEFAULT_MAX_SUBSTEPS = 6
_UE_DEFAULT_MAX_PHYSICS_DT = 1.0 / 30.0
_UE_DEFAULT_MIN_PHYSICS_DT = 0.0
_GATE_TOLERANCE = 1.0e-6
PROJECT_WIDE_PHYSICS_IMPACT = (
    "Config/DefaultEngine.ini [/Script/Engine.PhysicsSettings] is project-wide and affects "
    "all Chaos physics simulation in this project (vehicles, ragdolls, rigid bodies, and characters), "
    "not just KineGen robots."
)

CheckSeverity = Literal["pass", "advisory", "fail"]


class PreflightCheck:
    """One read-only deployment preflight result."""

    __slots__ = ("name", "passed", "detail", "severity", "tier")

    def __init__(
        self,
        name: str,
        passed: bool,
        detail: str,
        severity: CheckSeverity | None = None,
        tier: str | None = None,
    ) -> None:
        self.name = name
        self.passed = passed
        self.detail = detail
        self.severity: CheckSeverity = severity if severity is not None else ("pass" if passed else "fail")
        self.tier = tier


@dataclass(frozen=True, slots=True)
class PhysicsIniPlan:
    """Read-only diff and impact summary for applying KineGen Chaos substepping settings."""

    ini_path: Path
    created_section: bool
    changed: bool
    changes: tuple[tuple[str, str | None, str], ...]
    before_text: str
    after_text: str
    diff_lines: tuple[str, ...]
    impact_summary: str


@dataclass(frozen=True, slots=True)
class GameModulePlan:
    """Read-only plan for scaffolding a minimal C++ Game/Editor Target."""

    module_name: str
    already_has_modules: bool
    already_has_targets: bool
    prebuilt_game_binary: Path | None
    files_to_create: tuple[Path, ...]
    updates_uproject_modules: bool
    summary: str


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def resolve_project(project_dir: Path) -> tuple[Path, Path]:
    project_dir = project_dir.resolve()
    if project_dir.is_file() and project_dir.suffix.lower() == ".uproject":
        return project_dir.parent, project_dir
    if not project_dir.is_dir():
        raise InstallError(f"project directory does not exist: {project_dir}")
    uprojects = sorted(project_dir.glob("*.uproject"))
    if len(uprojects) != 1:
        raise InstallError(f"expected exactly one .uproject in {project_dir}, found {len(uprojects)}")
    return project_dir, uprojects[0]


def has_precompiled_game_binaries(project_root: Path) -> Path | None:
    candidates = (
        project_root / "Binaries" / "Win64" / "UnrealGame-UERLInterface.dll",
        project_root / "Plugins" / PLUGIN_NAME / "Binaries" / "Win64" / "UnrealGame-UERLInterface.dll",
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def _require_unredirected_path(path: Path) -> None:
    for part in (*reversed(path.parents), path):
        try:
            info = part.lstat()
        except FileNotFoundError:
            continue
        except OSError as exc:
            raise InstallError(f"cannot inspect install path {part}: {exc}") from exc
        attributes = getattr(info, "st_file_attributes", 0)
        if stat.S_ISLNK(info.st_mode) or attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise InstallError(f"cannot install through a redirected path (link or reparse point): {part}")


def _checked_install_path(path: Path) -> Path:
    supplied = path.absolute()
    normalized = Path(os.path.abspath(supplied))
    if supplied != normalized:
        _require_unredirected_path(supplied)
    _require_unredirected_path(normalized)
    return normalized


def _validate_plugin_descriptor(source: Path) -> None:
    descriptor = source / f"{PLUGIN_NAME}.uplugin"
    try:
        data = json.loads(descriptor.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as exc:
        raise InstallError(f"invalid plugin descriptor: {descriptor}: {exc}") from exc
    if not isinstance(data, dict):
        raise InstallError(f"plugin descriptor must be a JSON object: {descriptor}")


@contextmanager
def _plugin_installation(
    *, repo_root: Path, project_root: Path, from_package: Path | None, force: bool
) -> Iterator[str]:
    source = (from_package if from_package is not None else repo_root / "engine" / "Plugins" / PLUGIN_NAME).resolve()
    destination = _checked_install_path(project_root / "Plugins" / PLUGIN_NAME)
    if source == destination or source in destination.parents or destination in source.parents:
        raise InstallError("plugin source and destination overlap")
    _validate_plugin_descriptor(source)
    if destination.exists() and not force:
        yield f"skipped plugin (already present, use --force to overwrite): {destination}"
        return
    if destination.exists() and not destination.is_dir():
        raise InstallError(f"plugin destination is not a directory: {destination}")

    try:
        destination.parent.mkdir(parents=True, exist_ok=True)
        temporary = Path(tempfile.mkdtemp(prefix=".kinegen-install-", dir=destination.parent.parent))
    except OSError as exc:
        raise InstallError(f"cannot prepare plugin installation: {exc}") from exc
    staged, backup = temporary / "new", temporary / "previous"
    installed = keep_backup = False
    try:
        ignore = shutil.ignore_patterns(*PLUGIN_COPY_IGNORE) if from_package is None else None
        shutil.copytree(source, staged, ignore=ignore)
        _validate_plugin_descriptor(staged)
        _require_unredirected_path(destination)
        if destination.exists():
            if not force:
                yield f"skipped plugin (already present, use --force to overwrite): {destination}"
                return
            destination.rename(backup)
        staged.rename(destination)
        installed = True
        yield f"copied plugin -> {destination}"
    except BaseException as exc:
        try:
            if installed or backup.exists():
                _require_unredirected_path(destination)
                if installed:
                    destination.rename(staged)
                if backup.exists():
                    backup.rename(destination)
        except (InstallError, OSError) as rollback_error:
            keep_backup = True
            raise InstallError(
                f"plugin replacement failed: {exc}; rollback failed: {rollback_error}. "
                f"Recovery files retained in {temporary}; previous plugin: {backup}"
            ) from rollback_error
        if isinstance(exc, OSError):
            raise InstallError(f"plugin replacement failed: {exc}") from exc
        raise
    finally:
        if not keep_backup:
            shutil.rmtree(temporary, ignore_errors=True)


def copy_plugin(*, repo_root: Path, project_root: Path, from_package: Path | None, force: bool) -> str:
    with _plugin_installation(
        repo_root=repo_root, project_root=project_root, from_package=from_package, force=force
    ) as report:
        return report


def copy_demo_robot(*, repo_root: Path, project_root: Path, force: bool) -> list[str]:
    source_dir = repo_root / "engine" / "Content" / "Robots" / "PhantomX"
    target_dir = project_root / "Content" / "Robots" / "PhantomX"
    for name in DEMO_ROBOT_ASSETS:
        _require_unredirected_path(target_dir / name)
    target_dir.mkdir(parents=True, exist_ok=True)
    lines: list[str] = []
    for name in DEMO_ROBOT_ASSETS:
        source = source_dir / name
        if not source.is_file():
            raise InstallError(f"repo demo asset is missing: {source}")
        target = target_dir / name
        if target.exists() and not force:
            lines.append(f"skipped {name} (already present, use --force to overwrite)")
            continue
        shutil.copy2(source, target)
        lines.append(f"copied {name}")
    return lines


def enable_plugins(uproject_path: Path) -> str:
    raw = json.loads(uproject_path.read_text(encoding="utf-8-sig"))
    if not isinstance(raw, dict):
        raise InstallError(f"project descriptor must be a JSON object: {uproject_path}")
    data: dict[str, Any] = raw
    plugins: list[dict[str, Any]] = list(data.get("Plugins") or [])
    by_name = {str(entry.get("Name")): entry for entry in plugins if isinstance(entry, dict)}
    changed = False
    for name in REQUIRED_PLUGINS:
        existing = by_name.get(name)
        if existing is None:
            plugins.append({"Name": name, "Enabled": True})
            by_name[name] = plugins[-1]
            changed = True
            continue
        if existing.get("Enabled") is not True:
            existing["Enabled"] = True
            changed = True
    data["Plugins"] = plugins
    if changed:
        uproject_path.write_text(json.dumps(data, indent="\t", ensure_ascii=False) + "\n", encoding="utf-8")
        return f"enabled plugins in {uproject_path.name}: {', '.join(REQUIRED_PLUGINS)}"
    return f"plugins already enabled in {uproject_path.name}: {', '.join(REQUIRED_PLUGINS)}"


def _parse_sections(text: str) -> list[tuple[str | None, list[str]]]:
    sections: list[tuple[str | None, list[str]]] = [(None, [])]
    for raw_line in text.splitlines():
        stripped = raw_line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            sections.append((stripped, []))
            continue
        sections[-1][1].append(raw_line)
    return sections


def _set_key(lines: list[str], key: str, value: str) -> None:
    prefix = f"{key}="
    replacement = f"{key}={value}"
    for index, line in enumerate(lines):
        if line.strip().startswith(prefix):
            lines[index] = replacement
            return
    while lines and lines[-1].strip() == "":
        lines.pop()
    lines.append(replacement)


def _get_key(lines: list[str], key: str) -> str | None:
    prefix = f"{key}="
    for line in lines:
        stripped = line.strip()
        if stripped.startswith(prefix):
            return stripped[len(prefix) :]
    return None


def _parse_ini_bool(raw: str | None, default: bool) -> tuple[bool, bool]:
    if raw is None:
        return default, True
    normalized = raw.strip().lower()
    if normalized in {"true", "1", "yes"}:
        return True, True
    if normalized in {"false", "0", "no"}:
        return False, True
    return default, False


def _parse_ini_float(raw: str | None, default: float) -> float:
    if raw is None:
        return default
    try:
        return float(raw.strip())
    except ValueError:
        return math.nan


def _parse_ini_int(raw: str | None, default: int) -> int | None:
    if raw is None:
        return default
    try:
        return int(raw.strip())
    except ValueError:
        return None


def _required_substeps(dt_max: float, substep_dt: float) -> int:
    ratio = dt_max / substep_dt
    return max(2, math.ceil(ratio - max(1e-6, 8e-8 * max(1.0, abs(ratio)))))


def _format_float(value: float) -> str:
    return f"{value:.9g}"


def _render_sections(sections: list[tuple[str | None, list[str]]]) -> str:
    rendered: list[str] = []
    for header, lines in sections:
        if header is None:
            rendered.extend(lines)
            continue
        if rendered and rendered[-1].strip() != "":
            rendered.append("")
        rendered.append(header)
        rendered.extend(lines)
    return "\n".join(rendered).rstrip() + "\n"


def plan_physics_ini_changes(
    ini_path: Path,
    *,
    timing: ArtifactTiming | None = None,
) -> PhysicsIniPlan:
    before_text = ini_path.read_text(encoding="utf-8") if ini_path.exists() else ""
    sections = _parse_sections(before_text)
    physics_lines: list[str] | None = None
    for header, lines in sections:
        if header == PHYSICS_SECTION:
            physics_lines = lines
            break
    created_section = physics_lines is None
    if physics_lines is None:
        physics_lines = []
        sections.append((PHYSICS_SECTION, physics_lines))

    tracked_keys = (
        "bTickPhysicsAsync",
        "bSubstepping",
        "bSubsteppingAsync",
        "MaxSubstepDeltaTime",
        "MaxSubsteps",
        "MaxPhysicsDeltaTime",
        "MinPhysicsDeltaTime",
    )
    before_values = {key: _get_key(physics_lines, key) for key in tracked_keys}

    for key, value in PHYSICS_BOOLS.items():
        _set_key(physics_lines, key, value)

    target_dt = timing.physics_dt if timing is not None else DEFAULT_MAX_SUBSTEP_DELTA
    existing_dt = before_values["MaxSubstepDeltaTime"]
    parsed_dt = _parse_ini_float(existing_dt, math.nan) if existing_dt is not None else math.nan
    dt_ok = math.isfinite(parsed_dt) and 0 < parsed_dt <= target_dt + _GATE_TOLERANCE
    if not dt_ok:
        _set_key(physics_lines, "MaxSubstepDeltaTime", _format_float(target_dt))
        effective_dt = target_dt
    else:
        effective_dt = parsed_dt

    if timing is not None:
        required_steps = max(DEFAULT_MAX_SUBSTEPS, _required_substeps(timing.dt_max, effective_dt))
    else:
        required_steps = DEFAULT_MAX_SUBSTEPS

    existing_steps = before_values["MaxSubsteps"]
    parsed_steps = _parse_ini_int(existing_steps, -1) if existing_steps is not None else None
    if parsed_steps is None or parsed_steps < required_steps:
        _set_key(physics_lines, "MaxSubsteps", str(required_steps))

    if before_values["MaxPhysicsDeltaTime"] is None:
        _set_key(physics_lines, "MaxPhysicsDeltaTime", DEFAULT_MAX_PHYSICS_DELTA)

    if timing is not None and before_values["MinPhysicsDeltaTime"] is not None:
        min_dt = _parse_ini_float(before_values["MinPhysicsDeltaTime"], math.nan)
        if not math.isfinite(min_dt) or min_dt < 0.0 or min_dt > timing.dt_min + _GATE_TOLERANCE:
            _set_key(physics_lines, "MinPhysicsDeltaTime", "0.0")

    after_text = _render_sections(sections)
    changes: list[tuple[str, str | None, str]] = []
    for key in tracked_keys:
        after_val = _get_key(physics_lines, key)
        if after_val is not None and before_values[key] != after_val:
            changes.append((key, before_values[key], after_val))

    diff_lines = tuple(
        difflib.unified_diff(
            before_text.splitlines(),
            after_text.splitlines(),
            fromfile=f"a/{ini_path.name}",
            tofile=f"b/{ini_path.name}",
            lineterm="",
        )
    )

    return PhysicsIniPlan(
        ini_path=ini_path,
        created_section=created_section,
        changed=before_text != after_text,
        changes=tuple(changes),
        before_text=before_text,
        after_text=after_text,
        diff_lines=diff_lines,
        impact_summary=PROJECT_WIDE_PHYSICS_IMPACT,
    )


def upsert_physics_ini(ini_path: Path, *, timing: ArtifactTiming | None = None) -> str:
    plan = plan_physics_ini_changes(ini_path, timing=timing)
    if not plan.changed:
        return f"deploy physics keys already satisfied in {ini_path.as_posix()}"
    ini_path.parent.mkdir(parents=True, exist_ok=True)
    ini_path.write_text(plan.after_text, encoding="utf-8")
    action = "wrote" if plan.created_section else "updated"
    return f"{action} deploy physics keys in {ini_path.as_posix()}"


def module_name_from_uproject(uproject_path: Path) -> str:
    stem = re.sub(r"[^A-Za-z0-9_]", "", uproject_path.stem)
    if not stem:
        raise InstallError(f"cannot derive a C++ module name from {uproject_path.name}")
    if stem[0].isdigit():
        stem = f"G{stem}"
    return stem


def _write_if_absent(path: Path, contents: str) -> bool:
    if path.exists():
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(contents, encoding="utf-8")
    return True


def plan_game_module_scaffold(project_root: Path, uproject_path: Path) -> GameModulePlan:
    raw = json.loads(uproject_path.read_text(encoding="utf-8-sig"))
    if not isinstance(raw, dict):
        raise InstallError(f"project descriptor must be a JSON object: {uproject_path}")
    data: dict[str, Any] = raw
    name = module_name_from_uproject(uproject_path)
    prebuilt = has_precompiled_game_binaries(project_root)

    modules = data.get("Modules")
    if isinstance(modules, list) and len(modules) > 0:
        return GameModulePlan(
            module_name=name,
            already_has_modules=True,
            already_has_targets=False,
            prebuilt_game_binary=prebuilt,
            files_to_create=(),
            updates_uproject_modules=False,
            summary="skipped C++ game module (project already has Modules)",
        )

    source_root = project_root / "Source"
    game_target = source_root / f"{name}.Target.cs"
    editor_target = source_root / f"{name}Editor.Target.cs"
    if game_target.exists() or editor_target.exists():
        return GameModulePlan(
            module_name=name,
            already_has_modules=False,
            already_has_targets=True,
            prebuilt_game_binary=prebuilt,
            files_to_create=(),
            updates_uproject_modules=False,
            summary=f"skipped C++ game module (Source already has {name} targets)",
        )

    candidates = (
        game_target,
        editor_target,
        source_root / name / f"{name}.Build.cs",
        source_root / name / f"{name}.h",
        source_root / name / f"{name}.cpp",
    )
    to_create = tuple(path for path in candidates if not path.exists())
    return GameModulePlan(
        module_name=name,
        already_has_modules=False,
        already_has_targets=False,
        prebuilt_game_binary=prebuilt,
        files_to_create=to_create,
        updates_uproject_modules=True,
        summary=f"will scaffold minimal C++ game module {name} and register it in {uproject_path.name}",
    )


def scaffold_game_module(project_root: Path, uproject_path: Path) -> str:
    plan = plan_game_module_scaffold(project_root, uproject_path)
    if plan.already_has_modules or plan.already_has_targets:
        return plan.summary

    raw = json.loads(uproject_path.read_text(encoding="utf-8-sig"))
    if not isinstance(raw, dict):
        raise InstallError(f"project descriptor must be a JSON object: {uproject_path}")
    data: dict[str, Any] = raw
    name = plan.module_name
    source_root = project_root / "Source"
    game_target = source_root / f"{name}.Target.cs"
    editor_target = source_root / f"{name}Editor.Target.cs"

    wrote: list[str] = []
    if _write_if_absent(
        game_target,
        "using UnrealBuildTool;\n"
        "using System.Collections.Generic;\n\n"
        f"public class {name}Target : TargetRules\n"
        "{\n"
        f"\tpublic {name}Target(TargetInfo Target) : base(Target)\n"
        "\t{\n"
        "\t\tType = TargetType.Game;\n"
        "\t\tDefaultBuildSettings = BuildSettingsVersion.Latest;\n"
        "\t\tIncludeOrderVersion = EngineIncludeOrderVersion.Latest;\n"
        f'\t\tExtraModuleNames.Add("{name}");\n'
        "\t}\n"
        "}\n",
    ):
        wrote.append(game_target.name)
    if _write_if_absent(
        editor_target,
        "using UnrealBuildTool;\n"
        "using System.Collections.Generic;\n\n"
        f"public class {name}EditorTarget : TargetRules\n"
        "{\n"
        f"\tpublic {name}EditorTarget(TargetInfo Target) : base(Target)\n"
        "\t{\n"
        "\t\tType = TargetType.Editor;\n"
        "\t\tDefaultBuildSettings = BuildSettingsVersion.Latest;\n"
        "\t\tIncludeOrderVersion = EngineIncludeOrderVersion.Latest;\n"
        f'\t\tExtraModuleNames.Add("{name}");\n'
        "\t}\n"
        "}\n",
    ):
        wrote.append(editor_target.name)
    if _write_if_absent(
        source_root / name / f"{name}.Build.cs",
        "using UnrealBuildTool;\n\n"
        f"public class {name} : ModuleRules\n"
        "{\n"
        f"\tpublic {name}(ReadOnlyTargetRules Target) : base(Target)\n"
        "\t{\n"
        "\t\tPCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;\n"
        '\t\tPublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });\n'
        "\t}\n"
        "}\n",
    ):
        wrote.append(f"{name}.Build.cs")
    if _write_if_absent(source_root / name / f"{name}.h", '#pragma once\n\n#include "CoreMinimal.h"\n'):
        wrote.append(f"{name}.h")
    if _write_if_absent(
        source_root / name / f"{name}.cpp",
        f'#include "{name}.h"\n'
        '#include "Modules/ModuleManager.h"\n\n'
        f'IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, {name}, "{name}");\n',
    ):
        wrote.append(f"{name}.cpp")

    data["Modules"] = [{"Name": name, "Type": "Runtime", "LoadingPhase": "Default"}]
    uproject_path.write_text(json.dumps(data, indent="\t", ensure_ascii=False) + "\n", encoding="utf-8")
    return f"scaffolded empty C++ game module {name} ({', '.join(wrote)})"


def _check(
    name: str,
    passed: bool,
    detail: str,
    *,
    severity: CheckSeverity | None = None,
    tier: str | None = None,
) -> PreflightCheck:
    return PreflightCheck(name=name, passed=passed, detail=detail, severity=severity, tier=tier)


def read_artifact_timing(path: Path) -> ArtifactTiming:
    from kinegen.errors import ConfigError
    from kinegen.policy.artifact import PolicyArtifact

    try:
        return PolicyArtifact.read(path).timing
    except FileNotFoundError as exc:
        raise InstallError(f"missing artifact: {path}") from exc
    except (ConfigError, OSError, ValueError) as exc:
        raise InstallError(f"invalid artifact {path}: {exc}") from exc


@dataclass(frozen=True, slots=True)
class _PhysicsSnapshot:
    mode: str
    effective_dt: float
    dt_key: str
    min_physics_dt: float
    max_substeps: int | None


def _load_physics_section(ini_path: Path) -> tuple[list[str] | None, PreflightCheck | None]:
    if not ini_path.is_file():
        return [], None
    try:
        sections = _parse_sections(ini_path.read_text(encoding="utf-8"))
    except OSError as exc:
        return None, _check("physics", False, f"cannot read {ini_path}: {exc}", severity="fail", tier="Unsupported")
    for header, lines in sections:
        if header == PHYSICS_SECTION:
            return lines, None
    return [], None


def _parse_physics_snapshot(
    physics_lines: list[str],
    ini_path: Path,
) -> tuple[_PhysicsSnapshot | None, PreflightCheck | None]:
    async_enabled, async_ok = _parse_ini_bool(_get_key(physics_lines, "bTickPhysicsAsync"), False)
    substep_enabled, substep_ok = _parse_ini_bool(_get_key(physics_lines, "bSubstepping"), False)
    if not async_ok or not substep_ok:
        return None, _check(
            "physics",
            False,
            f"Unsupported boolean value in {ini_path} {PHYSICS_SECTION}",
            severity="fail",
            tier="Unsupported",
        )

    if async_enabled:
        return None, _check(
            "physics",
            False,
            f"Unsupported bTickPhysicsAsync=True in {ini_path} {PHYSICS_SECTION} (synchronous physics required)",
            severity="fail",
            tier="Unsupported",
        )
    if substep_enabled:
        mode, dt_key = "SyncSubstep", "MaxSubstepDeltaTime"
        effective_dt = _parse_ini_float(_get_key(physics_lines, dt_key), _UE_DEFAULT_SUBSTEP_DT)
    else:
        mode, dt_key = "SyncFrame", "MaxPhysicsDeltaTime"
        effective_dt = _parse_ini_float(_get_key(physics_lines, dt_key), _UE_DEFAULT_MAX_PHYSICS_DT)

    min_physics_dt = _parse_ini_float(_get_key(physics_lines, "MinPhysicsDeltaTime"), _UE_DEFAULT_MIN_PHYSICS_DT)
    max_substeps = _parse_ini_int(_get_key(physics_lines, "MaxSubsteps"), _UE_DEFAULT_MAX_SUBSTEPS)

    if not math.isfinite(effective_dt) or effective_dt <= 0.0:
        rendered_dt = _format_float(effective_dt) if math.isfinite(effective_dt) else "invalid"
        return None, _check(
            "physics",
            False,
            f"Unsupported Chaos step setting: {dt_key}={rendered_dt} (must be finite and > 0)",
            severity="fail",
            tier="Unsupported",
        )
    if not math.isfinite(min_physics_dt) or min_physics_dt < 0.0:
        rendered_min = _format_float(min_physics_dt) if math.isfinite(min_physics_dt) else "invalid"
        return None, _check(
            "physics",
            False,
            f"Unsupported MinPhysicsDeltaTime={rendered_min} (must be finite and >= 0)",
            severity="fail",
            tier="Unsupported",
        )
    return _PhysicsSnapshot(mode, effective_dt, dt_key, min_physics_dt, max_substeps), None


def _collect_physics_findings(
    snapshot: _PhysicsSnapshot,
    timing: ArtifactTiming | None,
) -> tuple[str, list[str], float]:
    dt_limit = timing.physics_dt if timing is not None else DEFAULT_MAX_SUBSTEP_DELTA
    dt_min = timing.dt_min if timing is not None else DEFAULT_MAX_SUBSTEP_DELTA
    dt_max = timing.dt_max if timing is not None else DEFAULT_MAX_SUBSTEP_DELTA * DEFAULT_MAX_SUBSTEPS

    findings: list[str] = []
    tier = "Ready"
    if snapshot.effective_dt > dt_limit + _GATE_TOLERANCE:
        ratio = snapshot.effective_dt / dt_limit
        tier = (
            "InstabilityRisk"
            if (snapshot.effective_dt > dt_max + _GATE_TOLERANCE or ratio > 2.0 + _GATE_TOLERANCE)
            else "TimingWarning"
        )
        findings.append(
            f"{snapshot.mode} step {snapshot.effective_dt * 1000.0:.2f} ms ({snapshot.dt_key}) "
            f"> policy physics_dt {dt_limit * 1000.0:.2f} ms"
        )

    if snapshot.mode == "SyncSubstep":
        required_steps = _required_substeps(dt_max, snapshot.effective_dt)
        if snapshot.max_substeps is None or snapshot.max_substeps < 0:
            tier = "TimingWarning" if tier == "Ready" else tier
            findings.append("MaxSubsteps must be a positive integer")
        elif snapshot.max_substeps < required_steps:
            tier = "TimingWarning" if tier == "Ready" else tier
            findings.append(
                f"MaxSubsteps={snapshot.max_substeps} < {required_steps} required for DtMax={dt_max * 1000.0:.1f} ms"
            )

    if snapshot.min_physics_dt > dt_min + _GATE_TOLERANCE:
        tier = "TimingWarning" if tier == "Ready" else tier
        findings.append(
            f"MinPhysicsDeltaTime={snapshot.min_physics_dt * 1000.0:.2f} ms > DtMin={dt_min * 1000.0:.2f} ms"
        )
    return tier, findings, dt_limit


def _evaluate_physics_check(
    *,
    project_root: Path,
    timing: ArtifactTiming | None,
    strict_physics: bool,
) -> PreflightCheck:
    ini_path = project_root / "Config" / "DefaultEngine.ini"
    physics_lines, read_error = _load_physics_section(ini_path)
    if read_error is not None:
        return read_error
    assert physics_lines is not None

    snapshot, parse_error = _parse_physics_snapshot(physics_lines, ini_path)
    if parse_error is not None:
        return parse_error
    assert snapshot is not None

    tier, findings, dt_limit = _collect_physics_findings(snapshot, timing)
    if not findings:
        return _check(
            "physics",
            True,
            f"Ready ({snapshot.mode}, solver_dt={snapshot.effective_dt * 1000.0:.2f} ms <= {dt_limit * 1000.0:.2f} ms)",
            severity="pass",
            tier="Ready",
        )

    if strict_physics:
        return _check(
            "physics",
            False,
            f"[{tier}] {'; '.join(findings)} (blocked by --strict-physics; "
            f"run 'kinegen deploy --project {project_root} --apply-physics --dry-run' to inspect diff)",
            severity="fail",
            tier=tier,
        )

    return _check(
        "physics",
        True,
        f"[{tier}] {'; '.join(findings)}. PIE runs in non-strict mode; "
        f"run 'kinegen deploy --project {project_root} --apply-physics --dry-run' "
        "to inspect Config/DefaultEngine.ini changes",
        severity="advisory",
        tier=tier,
    )


def _has_cpp_game_target(project_root: Path, data: Mapping[str, object], uproject_path: Path) -> Path | None:
    module_name = module_name_from_uproject(uproject_path)
    modules = data.get("Modules")
    has_module_entry = isinstance(modules, list) and any(
        isinstance(entry, Mapping) and entry.get("Name") == module_name for entry in modules
    )
    target_path = project_root / "Source" / f"{module_name}.Target.cs"
    if has_module_entry and target_path.is_file():
        return target_path
    source_dir = project_root / "Source"
    if source_dir.is_dir() and isinstance(modules, list) and len(modules) > 0:
        for candidate in sorted(source_dir.glob("*.Target.cs")):
            if not candidate.name.lower().endswith("editor.target.cs"):
                return candidate
    return None


def check_project(
    *,
    project_dir: Path,
    artifact: Path | None = None,
    strict_physics: bool = False,
) -> tuple[PreflightCheck, ...]:
    project_root, uproject_path = resolve_project(project_dir)
    checks: list[PreflightCheck] = []
    timing = None
    artifact_check = None
    if artifact is not None:
        try:
            timing = read_artifact_timing(artifact)
        except InstallError as exc:
            artifact_check = _check("artifact", False, str(exc))
        else:
            artifact_check = _check("artifact", True, str(artifact))
    try:
        raw = json.loads(uproject_path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        return (_check("uproject", False, f"cannot parse {uproject_path}: {exc}"),)
    if not isinstance(raw, Mapping):
        return (_check("uproject", False, f"project descriptor must be a JSON object: {uproject_path}"),)
    data = cast(Mapping[str, object], raw)

    raw_plugins = data.get("Plugins", [])
    plugins: dict[str, Mapping[str, object]] = {}
    if isinstance(raw_plugins, list):
        for entry in raw_plugins:
            if isinstance(entry, Mapping) and entry.get("Name"):
                plugins[str(entry.get("Name"))] = entry
    missing_plugins = [name for name in REQUIRED_PLUGINS if plugins.get(name, {}).get("Enabled") is not True]
    checks.append(
        _check(
            "plugins",
            not missing_plugins,
            "all required plugins enabled" if not missing_plugins else f"not enabled: {', '.join(missing_plugins)}",
        )
    )

    plugin_path = project_root / "Plugins" / PLUGIN_NAME / f"{PLUGIN_NAME}.uplugin"
    if not plugin_path.is_file():
        checks.append(_check("plugin", False, f"missing plugin descriptor: {plugin_path}"))
    else:
        try:
            json.loads(plugin_path.read_text(encoding="utf-8-sig"))
        except (OSError, json.JSONDecodeError) as exc:
            checks.append(_check("plugin", False, f"cannot parse {plugin_path}: {exc}"))
        else:
            checks.append(_check("plugin", True, str(plugin_path)))

    checks.append(
        _evaluate_physics_check(
            project_root=project_root,
            timing=timing,
            strict_physics=strict_physics,
        )
    )

    target_path = _has_cpp_game_target(project_root, data, uproject_path)
    prebuilt_binary = has_precompiled_game_binaries(project_root)
    if target_path is not None:
        checks.append(_check("packaging", True, f"C++ Game Target present ({target_path})"))
    elif prebuilt_binary is not None:
        checks.append(_check("packaging", True, f"prebuilt UnrealGame binaries present ({prebuilt_binary})"))
    else:
        checks.append(
            _check(
                "packaging",
                True,
                "Blueprint-only project without prebuilt UnrealGame binaries: PIE runs normally, "
                "but standalone Win64 packaging on an installed UE 5.8 engine requires a C++ Game Target "
                f"(add Tools > New C++ Class or run 'kinegen deploy --project {project_root} --init-cpp-target')",
                severity="advisory",
            )
        )

    if artifact_check is not None:
        checks.append(artifact_check)
    return tuple(checks)


def install(
    *,
    project_dir: Path,
    repo_root: Path,
    force: bool = False,
    from_package: Path | None = None,
    demo: str | None = None,
) -> list[str]:
    if demo not in {None, "phantomx"}:
        raise InstallError(f"unknown demo: {demo}")
    project_root, uproject_path = resolve_project(_checked_install_path(project_dir))
    _require_unredirected_path(uproject_path)
    try:
        project_data = json.loads(uproject_path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise InstallError(f"cannot parse {uproject_path}: {exc}") from exc
    if not isinstance(project_data, dict):
        raise InstallError(f"project descriptor must be a JSON object: {uproject_path}")
    if demo == "phantomx":
        for name in DEMO_ROBOT_ASSETS:
            source = repo_root / "engine" / "Content" / "Robots" / "PhantomX" / name
            if not source.is_file():
                raise InstallError(f"repo demo asset is missing: {source}")

    with _plugin_installation(
        repo_root=repo_root, project_root=project_root, from_package=from_package, force=force
    ) as plugin_report:
        reports = [plugin_report]
        if demo == "phantomx":
            reports.extend(copy_demo_robot(repo_root=repo_root, project_root=project_root, force=force))
        reports.extend(
            [
                enable_plugins(uproject_path),
                "demo: PhantomX assets installed" if demo == "phantomx" else "demo: none",
                "host Config/DefaultEngine.ini and Source/ left untouched",
            ]
        )
        for item in check_project(project_dir=project_root):
            if item.severity == "advisory":
                reports.append(f"[ADVISORY] {item.name}: {item.detail}")
        reports.append(
            "next: open the project in UE 5.8 Editor (or build its Editor target) and run UERL.CheckProject; "
            "use --check / --apply-physics --dry-run / --init-cpp-target only if you choose "
            "to modify host config or targets"
        )
    return reports


__all__ = [
    "DEFAULT_MAX_PHYSICS_DELTA",
    "DEFAULT_MAX_SUBSTEPS",
    "DEFAULT_MAX_SUBSTEP_DELTA",
    "DEMO_ROBOT_ASSETS",
    "GameModulePlan",
    "InstallError",
    "PHYSICS_BOOLS",
    "PHYSICS_SECTION",
    "PLUGIN_COPY_IGNORE",
    "PLUGIN_NAME",
    "PROJECT_WIDE_PHYSICS_IMPACT",
    "PhysicsIniPlan",
    "PreflightCheck",
    "REQUIRED_PLUGINS",
    "check_project",
    "copy_demo_robot",
    "copy_plugin",
    "default_repo_root",
    "enable_plugins",
    "has_precompiled_game_binaries",
    "install",
    "module_name_from_uproject",
    "plan_game_module_scaffold",
    "plan_physics_ini_changes",
    "read_artifact_timing",
    "resolve_project",
    "scaffold_game_module",
    "upsert_physics_ini",
]
