"""Initialize and validate the repository-local .kinegen.toml host configuration."""

from __future__ import annotations

import argparse
from pathlib import Path

from ..host import check_host, init_host_profile
from .boundary import guard


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Detect, validate, and write the repository-local UE 5.8 host configuration (.kinegen.toml).",
    )
    parser.add_argument("--ue-root", type=Path, help="Path to the Unreal Engine 5.8 root directory.")
    parser.add_argument("--project", type=Path, help="Path to the UE host .uproject file.")
    parser.add_argument(
        "--no-check",
        action="store_true",
        help="Only verify UnrealEditor-Cmd.exe, Build.bat, and .uproject exist before writing config.",
    )
    return parser


@guard
def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    profile = init_host_profile(
        ue_root=args.ue_root,
        project=args.project,
        validate=not args.no_check,
    )
    report = check_host(profile)
    print(f"[INIT] config={profile.config_path}")
    print(f"[INIT] ue_root={profile.ue_root} ({profile.sources['ue_root']})")
    print(f"[INIT] ue_executable={profile.ue_executable}")
    print(f"[INIT] project={profile.project} ({profile.sources['project']})")
    if not args.no_check:
        missing_builds = [check for check in report.checks if not check.ok]
        if missing_builds:
            print(
                "[NEXT] host Editor/Worker binaries are not built yet; run: uv run python scripts/dev.py build editor"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
