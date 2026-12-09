"""Validate policy_zoo/catalog.yaml schema and verify bundled UE/artifact files exist."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Any

import yaml

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CATALOG = REPO_ROOT / "policy_zoo" / "catalog.yaml"
VALID_STATUSES = frozenset({"bundled", "planned", "deprecated"})
REQUIRED_POLICY_KEYS = (
    "id",
    "robot",
    "task",
    "version",
    "status",
    "summary",
    "control_hz",
    "target_fps_cadence",
    "eval_card",
)
REQUIRED_EVAL_CARD_KEYS = (
    "terrain",
    "command_channels",
    "tracking_rmse_mps",
    "survival_rate",
    "notes",
)


def validate_catalog(catalog_path: Path = DEFAULT_CATALOG, repo_root: Path = REPO_ROOT) -> list[str]:
    """Return a list of validation error messages (empty list means valid)."""
    errors: list[str] = []
    if not catalog_path.is_file():
        return [f"Catalog file not found: {catalog_path}"]

    data: Any = yaml.safe_load(catalog_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        return ["Catalog root must be a YAML mapping."]

    if data.get("schema_version") != 1:
        errors.append(f"Unsupported schema_version: {data.get('schema_version')!r} (expected 1).")

    policies = data.get("policies")
    if not isinstance(policies, list) or not policies:
        errors.append("Catalog 'policies' must be a non-empty list.")
        return errors

    seen_ids: set[str] = set()
    bundled_count = 0
    for idx, entry in enumerate(policies):
        prefix = f"policies[{idx}]"
        if not isinstance(entry, dict):
            errors.append(f"{prefix}: entry must be a mapping.")
            continue

        for key in REQUIRED_POLICY_KEYS:
            if key not in entry:
                errors.append(f"{prefix}: missing required key '{key}'.")

        policy_id = entry.get("id")
        if not isinstance(policy_id, str) or not policy_id.strip():
            errors.append(f"{prefix}: 'id' must be a non-empty string.")
        elif policy_id in seen_ids:
            errors.append(f"{prefix}: duplicate policy id '{policy_id}'.")
        else:
            seen_ids.add(policy_id)

        status = entry.get("status")
        if status not in VALID_STATUSES:
            errors.append(
                f"{prefix} ({policy_id}): invalid status '{status}' "
                f"(expected one of {sorted(VALID_STATUSES)})."
            )

        control_hz = entry.get("control_hz")
        if not isinstance(control_hz, (int, float)) or control_hz <= 0:
            errors.append(f"{prefix} ({policy_id}): 'control_hz' must be a positive number.")

        eval_card = entry.get("eval_card")
        if not isinstance(eval_card, dict):
            errors.append(f"{prefix} ({policy_id}): 'eval_card' must be a mapping.")
        else:
            for ekey in REQUIRED_EVAL_CARD_KEYS:
                if ekey not in eval_card:
                    errors.append(f"{prefix} ({policy_id}): eval_card missing required key '{ekey}'.")

        repo_files = entry.get("repo_files", [])
        if not isinstance(repo_files, list):
            errors.append(f"{prefix} ({policy_id}): 'repo_files' must be a list.")
        elif status == "bundled":
            bundled_count += 1
            if not repo_files:
                errors.append(f"{prefix} ({policy_id}): bundled policy must declare at least one repo_files path.")
            for rel in repo_files:
                if not isinstance(rel, str) or not (repo_root / rel).is_file():
                    errors.append(f"{prefix} ({policy_id}): missing bundled repo file '{rel}'.")

    if bundled_count == 0:
        errors.append("Catalog must contain at least one 'bundled' policy.")

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", type=Path, default=DEFAULT_CATALOG)
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT)
    args = parser.parse_args(argv)

    errors = validate_catalog(args.catalog, args.repo_root)
    if errors:
        for err in errors:
            print(f"[ERROR] {err}")
        return 1
    print(f"[PASS] Policy Zoo catalog valid: {args.catalog}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
