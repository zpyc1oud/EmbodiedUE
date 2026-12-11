"""Read-only filesystem checks for the Windows/UE 5.8 EmbodiedUE training host."""

from __future__ import annotations

import json
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from .profile import HostProfile

_REQUIRED_PROJECT_PLUGINS = ("UERLEngine", "UERLTraining", "ProceduralMeshComponent", "NNERuntimeORT")
_REQUIRED_ENGINE_PLUGINS = ("ProceduralMeshComponent", "NNERuntimeORT")


@dataclass(frozen=True, slots=True)
class HostCheck:
    """One static observation with a stable code and corrective action."""

    code: str
    ok: bool
    path: str
    message: str
    action: str = ""


@dataclass(frozen=True, slots=True)
class HostReport:
    """Static evidence only; success does not establish runtime readiness."""

    checks: tuple[HostCheck, ...]

    @property
    def ok(self) -> bool:
        return all(check.ok for check in self.checks)


def _ue_asset_to_filesystem(project_root: Path, asset_path: str) -> Path | None:
    package = asset_path.split(".", 1)[0]
    if package.startswith("/Game/"):
        return project_root / "Content" / f"{package.removeprefix('/Game/')}.uasset"
    if package.startswith("/UERLEngine/"):
        return project_root / "Plugins/UERLEngine/Content" / f"{package.removeprefix('/UERLEngine/')}.uasset"
    return None


def _check_file(checks: list[HostCheck], path: Path, code: str, action: str) -> bool:
    try:
        with path.open("rb") as stream:
            prefix = stream.read(64)
        if not prefix:
            message = "File is empty."
        elif prefix.startswith(b"version https://git-lfs.github.com/spec/v1"):
            message = "Git LFS pointer; asset data has not been downloaded."
        else:
            checks.append(HostCheck(code, True, str(path), "File is present and is not an LFS pointer."))
            return True
    except OSError as exc:
        message = f"File is missing or unreadable: {exc}"
    checks.append(HostCheck(f"{code}_MISSING", False, str(path), message, action))
    return False


def _read_descriptor(checks: list[HostCheck], path: Path, code: str, action: str) -> dict[str, object] | None:
    if not _check_file(checks, path, code, action):
        return None
    try:
        value = json.loads(path.read_text(encoding="utf-8-sig"))
        if not isinstance(value, dict):
            raise ValueError("expected a JSON object")
    except (OSError, ValueError) as exc:
        checks.append(HostCheck(f"{code}_INVALID", False, str(path), str(exc), action))
        return None
    return value


def _check_project_plugins(checks: list[HostCheck], project_path: Path, project: dict[str, object]) -> None:
    plugins = project.get("Plugins", [])
    if not isinstance(plugins, list) or any(
        not isinstance(item, dict)
        or not isinstance(item.get("Name"), str)
        or ("Enabled" in item and not isinstance(item["Enabled"], bool))
        for item in plugins
    ):
        checks.append(
            HostCheck(
                "PROJECT_PLUGINS_INVALID",
                False,
                str(project_path),
                "Invalid Plugins array.",
                "Restore the Plugins array from engine/UERLHost.uproject.",
            )
        )
        return

    enabled = {item["Name"]: item.get("Enabled") for item in plugins}
    for name in _REQUIRED_PROJECT_PLUGINS:
        ok = enabled.get(name) is True
        checks.append(
            HostCheck(
                "PROJECT_PLUGIN_ENABLED",
                ok,
                str(project_path),
                f"{name}: explicitly enabled={ok}.",
                "" if ok else f"Enable {name} in the host project, as in engine/UERLHost.uproject.",
            )
        )


def _check_robot_assets(checks: list[HostCheck], project_root: Path, robot_ids: Sequence[str]) -> None:
    from ..assets.robots import ROBOT_ASSETS

    by_name = {cfg.name.lower(): cfg for cfg in ROBOT_ASSETS.values()}
    for robot_name in robot_ids:
        asset = ROBOT_ASSETS.get(robot_name) or by_name.get(robot_name.lower())
        if asset is None:
            available = ", ".join(sorted(by_name))
            checks.append(
                HostCheck(
                    "ROBOT_UNKNOWN",
                    False,
                    robot_name,
                    f"Unknown robot {robot_name!r}; registered robots: {available}.",
                    f"Pass a registered robot name via --robot ({available}).",
                )
            )
            continue
        fs_path = _ue_asset_to_filesystem(project_root, asset.asset_path)
        if fs_path is None:
            checks.append(
                HostCheck(
                    "ROBOT_ASSET_UNMAPPED",
                    False,
                    asset.asset_path,
                    f"Cannot map UE package path {asset.asset_path!r} to a project file.",
                    "Use a /Game/ or /UERLEngine/ asset path.",
                )
            )
        else:
            _check_file(
                checks,
                fs_path,
                "ROBOT_CONTENT",
                f"Run git lfs pull and verify robot asset for '{robot_name}'.",
            )


def _is_expected_ue_layout(executable: Path) -> bool:
    return (
        executable.name.lower() == "unrealeditor-cmd.exe"
        and executable.parent.name.lower() == "win64"
        and executable.parent.parent.name.lower() == "binaries"
        and executable.parent.parent.parent.name.lower() == "engine"
    )


def _check_ue_installation(checks: list[HostCheck], executable: Path) -> None:
    if not _is_expected_ue_layout(executable):
        checks.append(
            HostCheck(
                "UE_LAYOUT",
                False,
                str(executable),
                "Expected Engine/Binaries/Win64/UnrealEditor-Cmd.exe.",
                "Select UnrealEditor-Cmd.exe from the supported Windows UE 5.8 installation.",
            )
        )
        return

    engine = executable.parent.parent.parent
    _check_file(
        checks,
        engine / "Content/Maps/Entry.umap",
        "ENTRY_MAP",
        "Repair the selected UE installation's Engine content.",
    )
    for name in _REQUIRED_ENGINE_PLUGINS:
        try:
            candidates = sorted((engine / "Plugins").rglob(f"{name}.uplugin"))
        except OSError as exc:
            checks.append(
                HostCheck(
                    "ENGINE_PLUGIN_UNREADABLE",
                    False,
                    str(engine / "Plugins"),
                    str(exc),
                    "Restore read access to the selected UE installation's Plugins directory.",
                )
            )
            continue
        action = f"Install/enable the {name} engine plugin in the selected UE 5.8 installation."
        if not candidates:
            checks.append(
                HostCheck("ENGINE_PLUGIN_MISSING", False, str(engine / "Plugins"), f"{name} not found.", action)
            )
        else:
            _read_descriptor(checks, candidates[0], "ENGINE_PLUGIN", action)


def check_host(
    profile: HostProfile,
    *,
    robot_ids: Sequence[str] = (),
) -> HostReport:
    """Inspect the selected host without launching processes or changing files.

    Checks host executables, project/plugin descriptors, and compiled host/worker
    binaries. Pass ``robot_ids`` to additionally verify specific registered robot
    assets resolved dynamically from ``uerl.assets.robots``.
    """

    checks: list[HostCheck] = []
    _check_file(
        checks,
        profile.ue_executable,
        "UE_EXECUTABLE",
        "Install UE 5.8 or set --ue-executable to UnrealEditor-Cmd.exe.",
    )
    project = _read_descriptor(
        checks,
        profile.project,
        "PROJECT",
        "Set --project to a readable UERLHost.uproject JSON file.",
    )
    if profile.project.suffix.lower() != ".uproject":
        checks.append(
            HostCheck(
                "PROJECT_SUFFIX",
                False,
                str(profile.project),
                "Expected a .uproject file, not a directory.",
                "Set --project to the .uproject file.",
            )
        )
    if project is not None:
        _check_project_plugins(checks, profile.project, project)

    plugin_root = profile.project.parent / "Plugins/UERLEngine"
    training_plugin_root = profile.project.parent / "Plugins/UERLTraining"
    _read_descriptor(
        checks,
        plugin_root / "UERLEngine.uplugin",
        "UERL_PLUGIN",
        "Install the bundled UERLEngine plugin in the host.",
    )
    _read_descriptor(
        checks,
        training_plugin_root / "UERLTraining.uplugin",
        "UERL_TRAINING_PLUGIN",
        "Install the bundled UERLTraining plugin in the host.",
    )
    build_action = "Build UERLHostEditor Win64 Development with the selected UE 5.8 installation; see README.md."
    _check_file(checks, profile.project.parent / "Binaries/Win64/UnrealEditor-UERLHost.dll", "HOST_BUILD", build_action)
    _check_file(
        checks,
        training_plugin_root / "Binaries/Win64/UnrealEditor-UERLWorker.dll",
        "WORKER_BUILD",
        build_action,
    )
    if robot_ids:
        _check_robot_assets(checks, profile.project.parent, robot_ids)
    _check_ue_installation(checks, profile.ue_executable)
    return HostReport(tuple(checks))
