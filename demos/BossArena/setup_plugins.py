"""Sync UERLEngine and UERLTraining plugins into demos/BossArena/Plugins/."""

from __future__ import annotations

import argparse
import shutil
from pathlib import Path

IGNORE_PATTERNS = ("Binaries", "Intermediate", "Saved", "DerivedDataCache", ".vs")
PLUGIN_NAMES = ("UERLEngine", "UERLTraining")


def sync_plugins(*, force: bool = False, project_root: Path | None = None) -> None:
    """Copy repo plugins into the standalone BossArena UE project."""

    demo_root = Path(__file__).resolve().parent
    repo_root = demo_root.parents[1]
    source_root = repo_root / "engine" / "Plugins"
    target_root = (project_root if project_root is not None else demo_root) / "Plugins"
    target_root.mkdir(parents=True, exist_ok=True)

    for name in PLUGIN_NAMES:
        src = source_root / name
        dst = target_root / name
        if not src.is_dir():
            raise FileNotFoundError(f"Missing repo plugin directory: {src}")
        if dst.exists():
            if not force:
                print(f"[SKIP] {name} already exists at {dst} (pass --force to refresh)")
                continue
            shutil.rmtree(dst)
        shutil.copytree(src, dst, ignore=shutil.ignore_patterns(*IGNORE_PATTERNS))
        print(f"[PASS] Synced {name} -> {dst}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--force", action="store_true", help="Overwrite existing local plugin copies.")
    args = parser.parse_args(argv)
    sync_plugins(force=args.force)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
