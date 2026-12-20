"""Resolve and initialize the repository-local Unreal Engine 5.8 host configuration."""

from __future__ import annotations

import json
import os
import tomllib
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from ..errors import ConfigError

DEFAULT_CONFIG_FILENAME = ".kinegen.toml"
_LAUNCHER_INSTALLED_PATH = Path("C:/ProgramData/Epic/UnrealEngineLauncher/LauncherInstalled.dat")
_CANDIDATE_UE_ROOTS: tuple[Path, ...] = (
    Path("E:/Epic Games/UE_5.8"),
    Path("C:/Program Files/Epic Games/UE_5.8"),
    Path("D:/Epic Games/UE_5.8"),
    Path("E:/Program Files/UE_5.8"),
)
_OPTIONAL_PREBUILD_CHECK_CODES = frozenset({"HOST_BUILD_MISSING", "WORKER_BUILD_MISSING"})


def find_repo_root(anchor: Path | None = None) -> Path | None:
    start = (anchor or Path(__file__)).resolve()
    candidates = (start, *start.parents) if start.is_dir() else start.parents
    for parent in candidates:
        if (parent / "engine/UERLHost.uproject").is_file() or (parent / "pyproject.toml").is_file():
            return parent
    return None


def _default_config_path(anchor: Path | None = None) -> Path:
    repo_root = find_repo_root(anchor)
    return ((repo_root or Path.cwd()) / DEFAULT_CONFIG_FILENAME).resolve()


def _default_project_path(anchor: Path | None = None) -> Path:
    repo_root = find_repo_root(anchor)
    return ((repo_root or Path.cwd()) / "engine/UERLHost.uproject").resolve()


DEFAULT_CONFIG_PATH = _default_config_path()


def _ue_executable_for_root(ue_root: Path) -> Path:
    return (ue_root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe").resolve()


def _build_bat_for_root(ue_root: Path) -> Path:
    return (ue_root / "Engine/Build/BatchFiles/Build.bat").resolve()


def _infer_ue_root(ue_executable: Path) -> Path:
    resolved = ue_executable.expanduser().resolve()
    if len(resolved.parts) >= 5 and [part.lower() for part in resolved.parts[-4:-1]] == [
        "engine",
        "binaries",
        "win64",
    ]:
        return resolved.parents[3]
    return resolved.parent


def _is_valid_ue_root(ue_root: Path) -> bool:
    return _ue_executable_for_root(ue_root).is_file() and _build_bat_for_root(ue_root).is_file()


@dataclass(frozen=True, slots=True)
class HostProfile:
    """Selected host paths and their provenance; no runtime readiness is implied."""

    ue_root: Path
    ue_executable: Path
    project: Path
    config_path: Path
    sources: dict[str, str]

    @property
    def build_bat(self) -> Path:
        return _build_bat_for_root(self.ue_root)

    @property
    def run_uat_bat(self) -> Path:
        return (self.ue_root / "Engine/Build/BatchFiles/RunUAT.bat").resolve()


def detect_ue_root(
    *,
    launcher_manifest: Path | None = None,
    candidates: Sequence[Path] | None = None,
) -> Path | None:
    manifest = launcher_manifest or _LAUNCHER_INSTALLED_PATH
    if manifest.is_file():
        try:
            payload = json.loads(manifest.read_text(encoding="utf-8-sig"))
        except (OSError, ValueError):
            payload = None
        if isinstance(payload, dict):
            entries = payload.get("InstallationList")
            if isinstance(entries, list):
                ranked = sorted(
                    (
                        item
                        for item in entries
                        if isinstance(item, dict)
                        and isinstance(item.get("AppName"), str)
                        and item["AppName"].startswith("UE_5.8")
                        and isinstance(item.get("InstallLocation"), str)
                    ),
                    key=lambda item: (0 if item["AppName"] == "UE_5.8" else 1, item["AppName"]),
                )
                for item in ranked:
                    candidate = Path(item["InstallLocation"]).expanduser().resolve()
                    if _is_valid_ue_root(candidate):
                        return candidate

    for candidate in candidates if candidates is not None else _CANDIDATE_UE_ROOTS:
        resolved = candidate.expanduser().resolve()
        if _is_valid_ue_root(resolved):
            return resolved
    return None


def _load_config_payload(selected: Path) -> dict[str, str]:
    if not selected.is_file():
        raise ConfigError(
            f"Host config {selected} not found. Run 'uv run kinegen init' or 'uv run python scripts/dev.py init'.",
            code="HOST_CONFIG_MISSING",
        )
    try:
        with selected.open("rb") as stream:
            payload = tomllib.load(stream)
    except (OSError, ValueError) as exc:
        raise ConfigError(
            f"Cannot read host config {selected}: {exc}. Fix {selected.name} or re-run 'uv run kinegen init'.",
            code="INVALID_HOST_PROFILE",
        ) from exc

    unknown = payload.keys() - {"ue_root", "project"}
    if unknown:
        raise ConfigError(
            f"Unknown host config fields in {selected}: {', '.join(sorted(unknown))}. Use only ue_root and project.",
            code="INVALID_HOST_PROFILE",
        )
    validated: dict[str, str] = {}
    for key, value in payload.items():
        if not isinstance(value, str) or not value.strip():
            raise ConfigError(
                f"Host config {selected}: {key} must be a non-empty path string.",
                code="INVALID_HOST_PROFILE",
            )
        validated[key] = value
    return validated


def resolve_host_profile(
    *,
    config_path: Path | None = None,
    ue_root: Path | None = None,
    ue_executable: Path | None = None,
    project: Path | None = None,
) -> HostProfile:
    selected = (config_path if config_path is not None else DEFAULT_CONFIG_PATH).expanduser().resolve()
    needs_config = config_path is not None or (ue_root is None and ue_executable is None) or project is None
    payload = _load_config_payload(selected) if needs_config else {}
    sources: dict[str, str] = {}

    if ue_root is not None:
        resolved_root = ue_root.expanduser().resolve()
        sources["ue_root"] = "explicit"
    elif ue_executable is not None:
        resolved_root = _infer_ue_root(ue_executable)
        sources["ue_root"] = "inferred"
    elif "ue_root" in payload:
        resolved_root = (selected.parent / Path(payload["ue_root"]).expanduser()).resolve()
        sources["ue_root"] = "config"
    else:
        raise ConfigError(
            f"Host config {selected} is missing 'ue_root'. "
            "Run 'uv run kinegen init' or 'uv run python scripts/dev.py init'.",
            code="INVALID_HOST_PROFILE",
        )

    if ue_executable is not None:
        resolved_executable = ue_executable.expanduser().resolve()
        sources["ue_executable"] = "explicit"
    else:
        resolved_executable = _ue_executable_for_root(resolved_root)
        sources["ue_executable"] = "derived"

    if project is not None:
        resolved_project = project.expanduser().resolve()
        sources["project"] = "explicit"
    elif "project" in payload:
        resolved_project = (selected.parent / Path(payload["project"]).expanduser()).resolve()
        sources["project"] = "config"
    else:
        raise ConfigError(
            f"Host config {selected} is missing 'project'. "
            "Run 'uv run kinegen init' or 'uv run python scripts/dev.py init'.",
            code="INVALID_HOST_PROFILE",
        )

    return HostProfile(
        ue_root=resolved_root,
        ue_executable=resolved_executable,
        project=resolved_project,
        config_path=selected,
        sources=sources,
    )


def _format_toml_string(value: str) -> str:
    return json.dumps(value)


def init_host_profile(
    *,
    ue_root: Path | str | None = None,
    project: Path | str | None = None,
    config_path: Path | str | None = None,
    validate: bool = True,
) -> HostProfile:
    selected = Path(config_path).expanduser().resolve() if config_path is not None else DEFAULT_CONFIG_PATH
    if ue_root is not None:
        resolved_root = Path(ue_root).expanduser().resolve()
        root_source = "explicit"
    else:
        detected = detect_ue_root()
        if detected is None:
            raise ConfigError(
                "Could not find a UE 5.8 installation automatically. Pass --ue-root <path-to-UE_5.8>.",
                code="UE_ROOT_NOT_FOUND",
            )
        resolved_root = detected
        root_source = "detected"

    if project is not None:
        resolved_project = Path(project).expanduser().resolve()
        project_source = "explicit"
    else:
        resolved_project = _default_project_path(selected.parent)
        project_source = "default"

    resolved_executable = _ue_executable_for_root(resolved_root)
    profile = HostProfile(
        ue_root=resolved_root,
        ue_executable=resolved_executable,
        project=resolved_project,
        config_path=selected,
        sources={
            "ue_root": root_source,
            "ue_executable": "derived",
            "project": project_source,
        },
    )

    missing: list[str] = []
    if not profile.ue_executable.is_file():
        missing.append(f"UnrealEditor-Cmd.exe not found: {profile.ue_executable}")
    if not profile.build_bat.is_file():
        missing.append(f"Build.bat not found: {profile.build_bat}")
    if not profile.project.is_file():
        missing.append(f"Project file not found: {profile.project}")
    if missing:
        raise ConfigError("; ".join(missing), code="INVALID_HOST_PATHS")

    if validate:
        from .diagnostics import check_host

        report = check_host(profile)
        fatal = [check for check in report.checks if not check.ok and check.code not in _OPTIONAL_PREBUILD_CHECK_CODES]
        if fatal:
            details = "; ".join(f"{check.code}: {check.message}" for check in fatal)
            raise ConfigError(f"Host validation failed: {details}", code="INVALID_HOST_PROFILE")

    selected.parent.mkdir(parents=True, exist_ok=True)
    content = (
        f"ue_root = {_format_toml_string(profile.ue_root.as_posix())}\n"
        f"project = {_format_toml_string(profile.project.as_posix())}\n"
    )
    temporary = selected.with_name(f".{selected.name}.{os.getpid()}.tmp")
    try:
        temporary.write_text(content, encoding="utf-8")
        temporary.replace(selected)
    except OSError:
        temporary.unlink(missing_ok=True)
        raise

    return profile
