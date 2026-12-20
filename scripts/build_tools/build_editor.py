"""Build the UERLHostEditor target using the configured UE 5.8 installation."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT / "src") not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT / "src"))


def main(argv: list[str] | None = None) -> int:
    from kinegen.host import resolve_host_profile

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ue-root", type=Path, default=None, help="Override the configured UE 5.8 root directory.")
    parser.add_argument("--project", type=Path, default=None, help="Override the configured .uproject path.")
    parser.add_argument("--dry-run", action="store_true", help="Print the Build.bat command without executing it.")
    args = parser.parse_args(argv)

    profile = resolve_host_profile(ue_root=args.ue_root, project=args.project)
    build_bat = profile.build_bat
    if not build_bat.is_file():
        print(f"Build.bat not found: {build_bat}", file=sys.stderr)
        return 1
    if not profile.project.is_file():
        print(f"UE project not found: {profile.project}", file=sys.stderr)
        return 1

    command = [str(build_bat), "UERLHostEditor", "Win64", "Development", str(profile.project), "-WaitMutex"]
    print(subprocess.list2cmdline(command), flush=True)
    if args.dry_run:
        return 0
    return subprocess.run(command, cwd=_REPO_ROOT, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
