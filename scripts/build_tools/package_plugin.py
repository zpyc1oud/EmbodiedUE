"""Print or run UAT BuildPlugin for the UERLEngine Win64 editor/game plugin package."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

DEFAULT_ENGINE = Path(r"C:\Program Files\Epic Games\UE_5.8")
_ZIP_EXCLUDED_TOP_DIRS = frozenset({"Intermediate", "Saved", "DerivedDataCache"})


def repo_root_from_script() -> Path:
    return Path(__file__).resolve().parents[2]


def resolve_engine(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    env = os.environ.get("UE_ROOT") or os.environ.get("UE_58_ROOT")
    if env:
        return Path(env).resolve()
    return DEFAULT_ENGINE


def build_uat_command(*, engine_root: Path, repo_root: Path, output: Path) -> list[str]:
    uat = engine_root / "Engine" / "Build" / "BatchFiles" / "RunUAT.bat"
    plugin = repo_root / "engine" / "Plugins" / "UERLEngine" / "UERLEngine.uplugin"
    return [
        str(uat),
        "BuildPlugin",
        f"-Plugin={plugin}",
        f"-Package={output.resolve()}",
        "-TargetPlatforms=Win64",
    ]


def create_plugin_zip(*, package_dir: Path, zip_path: Path) -> Path:
    """Create a self-contained UERLEngine zip archive omitting Intermediate/Saved."""
    package_dir = package_dir.resolve()
    zip_path = zip_path.resolve()
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for file_path in sorted(package_dir.rglob("*")):
            if not file_path.is_file():
                continue
            rel = file_path.relative_to(package_dir)
            if rel.parts and rel.parts[0] in _ZIP_EXCLUDED_TOP_DIRS:
                continue
            archive.write(file_path, arcname=(Path("UERLEngine") / rel).as_posix())
    return zip_path


def _check_plugin_boundaries(repo_root: Path) -> bool:
    dev = repo_root / "scripts/dev.py"
    for path in (repo_root / "scripts/checks/check_arch_boundaries.py", dev):
        if not path.is_file():
            print(f"Plugin boundary checker not found: {path}", file=sys.stderr)
            return False
    completed = subprocess.run(
        [
            sys.executable,
            str(dev),
            "check",
            "boundaries",
            "--root",
            str(repo_root),
            "--rule",
            "UE_PLUGIN_SPLIT",
            "--rule",
            "UE_BUILD_CLOSURE",
            "--rule",
            "CPP_ROBOT_HARDCODE",
            "--rule",
            "PLUGIN_GAME_REF",
        ],
        check=False,
    )
    return completed.returncode == 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="UAT -Package output directory")
    parser.add_argument(
        "--engine",
        type=Path,
        default=None,
        help="UE 5.8 root (defaults to UE_ROOT or Epic install path)",
    )
    parser.add_argument("--repo-root", type=Path, default=None, help="repository root that owns UERLEngine.uplugin")
    parser.add_argument(
        "--zip",
        nargs="?",
        const="",
        default=None,
        help="Also bundle the built plugin into a zip archive (defaults to <output>.zip).",
    )
    parser.add_argument(
        "--skip-boundary-check",
        action="store_true",
        help="Skip PLUGIN_GAME_REF preflight check before packaging.",
    )
    parser.add_argument("--dry-run", action="store_true", help="print the UAT command without running it")
    args = parser.parse_args(argv)
    repo_root = args.repo_root.resolve() if args.repo_root is not None else repo_root_from_script()
    engine_root = resolve_engine(args.engine)
    command = build_uat_command(engine_root=engine_root, repo_root=repo_root, output=args.output)
    printable = subprocess.list2cmdline(command)
    print(printable)
    if args.dry_run:
        return 0
    if not args.skip_boundary_check and not _check_plugin_boundaries(repo_root):
        print(
            "Plugin boundary check failed (UE_PLUGIN_SPLIT/UE_BUILD_CLOSURE/CPP_ROBOT_HARDCODE/PLUGIN_GAME_REF).",
            file=sys.stderr,
        )
        return 1
    uat = Path(command[0])
    if not uat.is_file():
        print(f"RunUAT.bat not found: {uat}", file=sys.stderr)
        return 1
    completed = subprocess.run(command, check=False)
    if completed.returncode != 0:
        return completed.returncode
    for stale_dir in _ZIP_EXCLUDED_TOP_DIRS:
        candidate = args.output.resolve() / stale_dir
        if candidate.is_dir():
            shutil.rmtree(candidate, ignore_errors=True)
    if args.zip is not None:
        zip_target = Path(args.zip) if args.zip else args.output.resolve().with_suffix(".zip")
        created = create_plugin_zip(package_dir=args.output, zip_path=zip_target)
        print(f"Created plugin archive: {created}")
    return 0
