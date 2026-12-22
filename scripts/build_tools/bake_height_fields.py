"""Bake and reopen static height fields using the project's Unreal Editor."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT / "src") not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT / "src"))

_LFS_HEADER = b"version https://git-lfs.github.com/spec/v1"


def preflight(project: Path, map_package: str, *, atlas: bool) -> None:
    if not re.fullmatch(r"/Game/(?:[A-Za-z0-9_]+/)*[A-Za-z0-9_]+", map_package):
        raise ValueError("Map must be a /Game/... long package name.")
    map_file = (project.parent / "Content" / map_package.removeprefix("/Game/")).with_suffix(".umap")
    if not map_file.is_file():
        raise ValueError(f"Map file not found: {map_file}")
    files = [map_file]
    if atlas:
        sidecar = map_file.with_suffix(".atlas")
        if not sidecar.is_file():
            raise ValueError(f"Atlas sidecar not found: {sidecar}")
        files.extend(sorted(map_file.parent.glob("*.uasset")))
    for path in files:
        with path.open("rb") as stream:
            if stream.read(len(_LFS_HEADER)) == _LFS_HEADER:
                raise ValueError(f"Git LFS pointer, not an Unreal package: {path}. Run git lfs pull.")


def run_bake(
    editor: Path,
    project: Path,
    map_package: str,
    *,
    atlas: bool,
    verify_only: bool,
) -> int:
    preflight(project, map_package, atlas=atlas)
    command = [
        str(editor),
        str(project),
        "-run=UERLHeightField",
        f"-map={map_package}",
        "-unattended",
        "-nop4",
        "-nullrhi",
    ]
    if atlas:
        command.append("-atlas")
    # A second editor process reads saved packages, not in-memory bake results.
    if not verify_only:
        result = subprocess.run(command, check=False).returncode
        if result:
            return result
    return subprocess.run([*command, "-verifyonly"], check=False).returncode


def main(argv: list[str] | None = None) -> int:
    from kinegen.host import resolve_host_profile

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--map", required=True, help="Long UE package path: /Game/Path/Map")
    parser.add_argument("--ue-root", type=Path, default=None)
    parser.add_argument("--project", type=Path, default=None)
    parser.add_argument("--atlas", action="store_true", help="Prepare one binding per atlas column.")
    parser.add_argument("--verify-only", action="store_true", help="Check the on-disk bake without changing it.")
    args = parser.parse_args(argv)
    try:
        profile = resolve_host_profile(ue_root=args.ue_root, project=args.project)
        return run_bake(
            profile.ue_executable,
            profile.project,
            args.map,
            atlas=args.atlas,
            verify_only=args.verify_only,
        )
    except (ValueError, OSError) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
