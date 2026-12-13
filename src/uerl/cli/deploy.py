"""Install the runtime into a UE project, run diagnostics, or opt-in to host changes."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path
from typing import TYPE_CHECKING

from ..application.project_installer import (
    InstallError,
    check_project,
    default_repo_root,
    install,
    plan_game_module_scaffold,
    plan_physics_ini_changes,
    resolve_project,
    scaffold_game_module,
    upsert_physics_ini,
)
from ..core.config.options import RESOLVED_CONFIG_FILENAME
from ..core.config.snapshot import resolved_config_from_yaml
from ..errors import ConfigError
from ..host import resolve_host_profile
from .boundary import guard

if TYPE_CHECKING:
    from ..policy.artifact import ArtifactTiming

REPO_ROOT = default_repo_root()
_ASSET_NAME = re.compile(r"[^A-Za-z0-9_]+")


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Install UERLEngine into a UE project, diagnose host readiness, or opt-in to physics/target changes."
        )
    )
    parser.add_argument("--project", required=True, type=Path, help="Target project directory or .uproject.")
    parser.add_argument("--demo", choices=("phantomx",), help="Also install the PhantomX demo assets.")
    parser.add_argument("--force", action="store_true", help="Overwrite an existing plugin copy and demo assets.")
    parser.add_argument("--from-package", type=Path, help="Prebuilt plugin directory instead of this repo's plugin.")
    parser.add_argument("--check", action="store_true", help="Read-only preflight; does not modify the project.")
    parser.add_argument(
        "--strict-physics",
        action="store_true",
        help="With --check, treat physics timing warnings and instability risk advisories as failures.",
    )
    parser.add_argument(
        "--apply-physics",
        action="store_true",
        help="Explicitly apply recommended UERL Chaos substepping settings to Config/DefaultEngine.ini.",
    )
    parser.add_argument(
        "--init-cpp-target",
        action="store_true",
        help="Scaffold a minimal C++ Game/Editor Target for standalone packaging without copying the plugin.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="With --apply-physics or --init-cpp-target, preview exact changes without writing files.",
    )
    parser.add_argument(
        "--artifact",
        help="A .uerlpol file, a Run directory, or 'latest'. 'latest' requires --task.",
    )
    parser.add_argument("--task", help="Task ID used to resolve 'latest' and the default RobotMesh.")
    parser.add_argument("--asset", help="UE package for the imported policy. Defaults from --task.")
    parser.add_argument("--robotmesh", help="UE mesh package. Defaults from --task or the Run's resolved config.")
    parser.add_argument(
        "--replace-existing",
        action="store_true",
        help="Pass -replaceexisting so the commandlet updates an asset that already exists.",
    )
    parser.add_argument(
        "--import",
        dest="import_artifact",
        action="store_true",
        help="Run the UERLPolicyImport commandlet after preparing the project.",
    )
    parser.add_argument(
        "--host-profile",
        type=Path,
        help="TOML profile; else UERL_HOST_PROFILE or ~/.uerl/host.toml.",
    )
    parser.add_argument(
        "--ue-executable",
        type=Path,
        default=None,
        help="Override the profile's UnrealEditor executable path.",
    )
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="Repository that owns the source plugin.")
    return parser


def _resolve_artifact(reference: str, task_id: str | None) -> tuple[Path, Path | None]:
    """Return ``(artifact, run_directory)``. A bare file has no Run directory."""

    path = Path(reference)
    if reference != "latest" and path.is_file():
        run_directory = path.parent.parent if path.parent.name == "exported" else None
        return path, run_directory
    from ..training.runs import resolve_run_directory

    run_directory = resolve_run_directory(reference, task_id=task_id)
    return _artifact_in_run(run_directory, task_id), run_directory


def _artifact_in_run(run_directory: Path, task_id: str | None) -> Path:
    exported = run_directory / "exported"
    if task_id:
        preferred = exported / f"{task_id}.uerlpol"
        if preferred.is_file():
            return preferred
    files = sorted(exported.glob("*.uerlpol")) if exported.is_dir() else []
    if len(files) == 1:
        return files[0]
    if len(files) > 1:
        names = ", ".join(path.name for path in files)
        raise FileNotFoundError(f"multiple artifacts in {exported}: {names}; pass --task or the file")
    raise FileNotFoundError(f"no .uerlpol under {exported}")


def _read_artifact_timing(artifact: Path | None) -> ArtifactTiming | None:
    if artifact is None or not artifact.is_file():
        return None
    try:
        from ..policy.artifact import PolicyArtifact

        return PolicyArtifact.read(artifact).timing
    except (OSError, ValueError, ConfigError):
        return None


def _package_path(asset_path: str) -> str:
    package, dot, asset = asset_path.rpartition(".")
    if dot and package.startswith("/") and package.rsplit("/", 1)[-1] == asset:
        return package
    return asset_path


def _mesh_from_task(task_id: str) -> str:
    from ..application.run_config import build_run_config

    return _package_path(build_run_config(task_id).worker.robot_asset_path)


def _mesh_from_run(run_directory: Path | None) -> str | None:
    if run_directory is None:
        return None
    path = run_directory / RESOLVED_CONFIG_FILENAME
    try:
        text = path.read_text(encoding="utf-8")
        payload = resolved_config_from_yaml(text, path=str(path))
    except (OSError, UnicodeDecodeError, ConfigError, TypeError, ValueError):
        return None
    worker = payload.get("worker") if isinstance(payload, dict) else None
    asset = worker.get("robot_asset_path") if isinstance(worker, dict) else None
    if not isinstance(asset, str) or not asset:
        return None
    return _package_path(asset)


def _policy_asset(task_id: str) -> str:
    name = _ASSET_NAME.sub("", task_id) or "Policy"
    return f"/Game/UERLEngine/Policies/{name}"


def _import_command(
    *,
    ue_executable: Path,
    uproject: Path,
    artifact: Path,
    asset: str,
    robotmesh: str,
    replace_existing: bool,
) -> list[str]:
    command = [
        str(ue_executable),
        str(uproject),
        "-run=UERLPolicyImport",
        f"-artifact={artifact}",
        f"-asset={asset}",
        f"-robotmesh={robotmesh}",
        "-unattended",
        "-nop4",
    ]
    if replace_existing:
        command.append("-replaceexisting")
    return command


def _validate_deploy_args(parser: argparse.ArgumentParser, args: argparse.Namespace) -> None:
    has_install_flags = args.force or args.demo is not None or args.from_package is not None
    if args.check and (
        has_install_flags or args.import_artifact or args.init_cpp_target or args.apply_physics or args.dry_run
    ):
        parser.error(
            "--check cannot be combined with install, --init-cpp-target, --apply-physics, --dry-run, or --import"
        )
    if args.apply_physics and (has_install_flags or args.import_artifact or args.init_cpp_target):
        parser.error("--apply-physics cannot be combined with install, --init-cpp-target, or --import")
    if args.init_cpp_target and (
        has_install_flags or args.import_artifact or args.artifact or args.apply_physics or args.strict_physics
    ):
        parser.error(
            "--init-cpp-target cannot be combined with install, --apply-physics, --strict-physics, "
            "or --artifact/--import"
        )
    if args.dry_run and not (args.apply_physics or args.init_cpp_target):
        parser.error("--dry-run requires --apply-physics or --init-cpp-target")
    if args.strict_physics and not args.check:
        parser.error("--strict-physics requires --check")
    if args.import_artifact and args.artifact is None:
        parser.error("--import requires --artifact")


def _resolve_deploy_artifact(args: argparse.Namespace) -> tuple[Path | None, str | None, str | None]:
    robotmesh: str | None = args.robotmesh
    asset: str | None = args.asset
    if args.artifact is None:
        return None, robotmesh, asset
    artifact, run_directory = _resolve_artifact(args.artifact, args.task)
    if robotmesh is None and args.task:
        robotmesh = _mesh_from_task(args.task)
    if robotmesh is None:
        robotmesh = _mesh_from_run(run_directory)
    if asset is None and args.task:
        asset = _policy_asset(args.task)
    return artifact, robotmesh, asset


def _run_init_cpp_target(args: argparse.Namespace) -> int:
    project_root, uproject = resolve_project(args.project)
    if args.dry_run:
        module_plan = plan_game_module_scaffold(project_root, uproject)
        print(f"[DRY-RUN] {module_plan.summary}")
        if module_plan.prebuilt_game_binary is not None:
            print(f"[INFO] prebuilt UnrealGame binary already present: {module_plan.prebuilt_game_binary}")
        for target_file in module_plan.files_to_create:
            print(f"[DRY-RUN] create {target_file}")
        if module_plan.updates_uproject_modules:
            print(f"[DRY-RUN] add Modules entry '{module_plan.module_name}' to {uproject.name}")
        return 0
    print(scaffold_game_module(project_root, uproject))
    print("[NEXT] regenerate Visual Studio project files or build the project target before Win64 packaging")
    return 0


def _run_apply_physics(args: argparse.Namespace, artifact: Path | None) -> int:
    project_root, _uproject = resolve_project(args.project)
    timing = _read_artifact_timing(artifact)
    physics_plan = plan_physics_ini_changes(project_root / "Config" / "DefaultEngine.ini", timing=timing)
    print(f"[IMPACT] {physics_plan.impact_summary}")
    if not physics_plan.changed:
        print(f"deploy physics keys already satisfied in {physics_plan.ini_path.as_posix()}")
        return 0
    for line in physics_plan.diff_lines:
        print(line)
    if args.dry_run:
        print(f"[DRY-RUN] No files modified ({physics_plan.ini_path}).")
        return 0
    print(upsert_physics_ini(physics_plan.ini_path, timing=timing))
    return 0


def _run_project_check(args: argparse.Namespace, artifact: Path | None) -> bool:
    checks = (
        check_project(project_dir=args.project, artifact=artifact, strict_physics=True)
        if args.strict_physics
        else check_project(project_dir=args.project, artifact=artifact)
    )
    has_failure = False
    for check in checks:
        if not check.passed or check.severity == "fail":
            status = "FAIL"
            has_failure = True
        elif check.severity == "advisory":
            status = "WARN"
        else:
            status = "PASS"
        print(f"[{status}] {check.name}: {check.detail}")
        if check.name == "physics" and check.tier not in {None, "Ready"}:
            project_root, _uproject = resolve_project(args.project)
            physics_plan = plan_physics_ini_changes(
                project_root / "Config" / "DefaultEngine.ini",
                timing=_read_artifact_timing(artifact),
            )
            print(f"[DIFF] {physics_plan.impact_summary}")
            for diff_line in physics_plan.diff_lines:
                print(diff_line)
    return has_failure


def _run_artifact_import(
    args: argparse.Namespace,
    *,
    artifact: Path,
    asset: str,
    robotmesh: str,
) -> int:
    project_root, uproject = resolve_project(args.project)
    del project_root
    ue_executable = resolve_host_profile(
        profile_path=args.host_profile,
        ue_executable=args.ue_executable,
    ).ue_executable
    command = _import_command(
        ue_executable=ue_executable,
        uproject=uproject,
        artifact=artifact,
        asset=asset,
        robotmesh=robotmesh,
        replace_existing=args.replace_existing,
    )
    print(f"[NEXT] {subprocess.list2cmdline(command)}")
    if not args.import_artifact:
        print(
            "[NEXT] add --import to run that command, then run UERL.CheckProject "
            "and place AUERLRobotPawn with DefaultBehavior assigned"
        )
        return 0
    if not ue_executable.is_file():
        print(f"[FAIL] Unreal Editor not found: {ue_executable}")
        return 1
    return subprocess.run(command, check=False).returncode


@guard
def main(argv: list[str] | None = None) -> int:
    parser = _parser()
    args = parser.parse_args(argv)
    _validate_deploy_args(parser, args)

    artifact, robotmesh, asset = _resolve_deploy_artifact(args)
    if artifact is not None and args.import_artifact and (not robotmesh or not asset):
        print("[FAIL] pass --task or both --asset and --robotmesh")
        return 1

    try:
        if args.init_cpp_target:
            return _run_init_cpp_target(args)
        if args.apply_physics:
            return _run_apply_physics(args, artifact)
        if args.check:
            if _run_project_check(args, artifact):
                return 1
        else:
            for line in install(
                project_dir=args.project,
                repo_root=args.repo_root.resolve(),
                force=args.force,
                from_package=args.from_package,
                demo=args.demo,
            ):
                print(line)

        if artifact is None:
            print("[NEXT] open the project, compile if needed, then run UERL.CheckProject")
            return 0
        if not robotmesh or not asset:
            print("[NEXT] pass --task or both --asset and --robotmesh to print the import command")
            return 1 if args.import_artifact else 0
        return _run_artifact_import(args, artifact=artifact, asset=asset, robotmesh=robotmesh)
    except InstallError as exc:
        print(f"[FAIL] {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
