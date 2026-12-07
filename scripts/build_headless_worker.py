"""Cook and stage a standalone headless UERLHost worker binary via Unreal Automation Tool."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from collections.abc import Sequence
from pathlib import Path

_CANDIDATE_UE_ROOTS = (
    Path(r"E:\Epic Games\UE_5.8"),
    Path(r"C:\Program Files\Epic Games\UE_5.8"),
)
_SUPPORTED_CONFIGS = ("Development", "Test")


def repo_root_from_script() -> Path:
    """Return the repository root containing ``scripts/``."""
    return Path(__file__).resolve().parents[1]


def resolve_engine_root(explicit: Path | None = None) -> Path:
    """Resolve the Unreal Engine 5.8 root from CLI override, env vars, or standard install paths."""
    if explicit is not None:
        return explicit.resolve()
    env = os.environ.get("UE_ROOT") or os.environ.get("UE_58_ROOT")
    if env:
        return Path(env).resolve()
    for candidate in _CANDIDATE_UE_ROOTS:
        if candidate.is_dir():
            return candidate.resolve()
    return _CANDIDATE_UE_ROOTS[-1]


def _resolve_repo_path(raw: Path | str, repo_root: Path) -> Path:
    path = Path(raw)
    if path.is_absolute():
        return path.resolve()
    cwd_candidate = Path.cwd() / path
    if cwd_candidate.exists():
        return cwd_candidate.resolve()
    return (repo_root / path).resolve()


def resolve_staged_executable(output_dir: Path, config: str = "Development") -> Path:
    """Return the real staged Win64 binary inside ``output_dir``, not the top-level wrapper."""
    if config not in _SUPPORTED_CONFIGS:
        raise ValueError(f"unsupported config {config!r}; expected one of {_SUPPORTED_CONFIGS}")
    binary_name = "UERLHost.exe" if config == "Development" else f"UERLHost-Win64-{config}.exe"
    return output_dir.resolve() / "Windows" / "UERLHost" / "Binaries" / "Win64" / binary_name


def build_uat_command(
    *,
    engine_root: Path,
    project: Path,
    output_dir: Path,
    config: str = "Development",
    cook_dirs: Sequence[Path] = (),
    maps: str = "/Game/Maps/NewMap",
    skip_build: bool = False,
) -> list[str]:
    """Construct the ``RunUAT.bat BuildCookRun`` command without ``-cookall``."""
    if config not in _SUPPORTED_CONFIGS:
        raise ValueError(f"unsupported config {config!r}; expected one of {_SUPPORTED_CONFIGS}")
    uat = engine_root.resolve() / "Engine" / "Build" / "BatchFiles" / "RunUAT.bat"
    command = [
        str(uat),
        "BuildCookRun",
        f"-project={project.resolve()}",
        "-platform=Win64",
        "-target=UERLHost",
        f"-clientconfig={config}",
        "-cook",
    ]
    if not skip_build:
        command.append("-build")
    command.extend(
        [
            "-stage",
            "-pak",
            "-iostore",
            "-archive",
            f"-archivedirectory={output_dir.resolve()}",
        ]
    )
    if maps:
        command.append(f"-map={maps}")
    command.extend(["-unattended", "-nop4"])
    if cook_dirs:
        cook_flags = " ".join(f"-COOKDIR={Path(directory).resolve().as_posix()}" for directory in cook_dirs)
        command.append(f"-AdditionalCookerOptions={cook_flags}")
    return command


def main(argv: list[str] | None = None) -> int:
    """Parse arguments and either print or execute the headless worker cook/stage build."""
    repo_root = repo_root_from_script()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--ue-root",
        type=Path,
        default=None,
        help="UE 5.8 root directory (defaults to UE_ROOT / UE_58_ROOT / standard install path).",
    )
    parser.add_argument(
        "--project",
        type=Path,
        default=repo_root / "engine" / "UERLHost.uproject",
        help="Path to UERLHost.uproject.",
    )
    parser.add_argument(
        "--config",
        choices=_SUPPORTED_CONFIGS,
        default="Development",
        help="Target build configuration for UERLHost.",
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=repo_root / ".scratch" / "cooked-host",
        help="Archive output directory for staged Win64 binaries and paks.",
    )
    parser.add_argument(
        "--cook-dirs",
        type=Path,
        action="append",
        default=None,
        help="Additional asset directories to cook via -COOKDIR (repeatable; defaults to engine/Content/Robots).",
    )
    parser.add_argument(
        "--maps",
        default="/Game/Maps/NewMap",
        help="Map name(s) passed to UAT -map=.",
    )
    parser.add_argument(
        "--skip-build",
        action="store_true",
        help="Pass straight to cook/stage/pak without compiling via -build.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print the UAT command and expected binary path without running UAT.",
    )
    args = parser.parse_args(argv)

    engine_root = resolve_engine_root(args.ue_root)
    project = _resolve_repo_path(args.project, repo_root)
    output_dir = _resolve_repo_path(args.output_dir, repo_root)
    raw_cook_dirs = args.cook_dirs if args.cook_dirs is not None else [repo_root / "engine" / "Content" / "Robots"]
    cook_dirs = [_resolve_repo_path(item, repo_root) for item in raw_cook_dirs]

    command = build_uat_command(
        engine_root=engine_root,
        project=project,
        output_dir=output_dir,
        config=args.config,
        cook_dirs=cook_dirs,
        maps=args.maps,
        skip_build=args.skip_build,
    )
    staged_exe = resolve_staged_executable(output_dir, args.config)
    print(subprocess.list2cmdline(command))
    print(f"Expected staged executable: {staged_exe}")
    if args.dry_run:
        return 0

    uat_path = Path(command[0])
    if not uat_path.is_file():
        print(f"RunUAT.bat not found: {uat_path}", file=sys.stderr)
        return 1
    completed = subprocess.run(command, check=False)
    if completed.returncode != 0:
        return int(completed.returncode)
    if not staged_exe.is_file():
        print(f"Staged headless worker executable missing: {staged_exe}", file=sys.stderr)
        return 1
    print(f"Headless worker ready: {staged_exe}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
