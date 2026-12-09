"""Export a trained RSL-RL checkpoint offline into a .uerlpol policy artifact."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Any

import yaml

from uerl.cli.boundary import guard, parse_overrides, validate_saved_run_overrides
from uerl.cli.flags import EXPORT_FLAGS, add_common_flags, apply_common_flags
from uerl.core.config.yaml_loader import load_unique_yaml
from uerl.errors import ConfigError


def find_run_directory_for_checkpoint(checkpoint: Path) -> Path | None:
    """Lazy wrapper so importing uerl.cli.export stays torch-free while remaining patchable."""
    from uerl.application.run_config import find_run_directory_for_checkpoint as _impl

    return _impl(checkpoint)


def load_run_config_source(*args: Any, **kwargs: Any) -> Any:
    """Lazy wrapper so importing uerl.cli.export stays torch-free while remaining patchable."""
    from uerl.application.run_config import load_run_config_source as _impl

    return _impl(*args, **kwargs)


def export_policy_offline(*args: Any, **kwargs: Any) -> Any:
    """Lazy wrapper so importing uerl.cli.export stays torch-free while remaining patchable."""
    from uerl.training.export import export_policy_offline as _impl

    return _impl(*args, **kwargs)


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Export one RSL-RL checkpoint offline to a .uerlpol artifact "
            "using the Run's recorded export_contract.yaml."
        ),
    )
    parser.add_argument(
        "--task",
        help="Optional with a Run snapshot; required for 'latest' and must match the saved Task ID.",
    )
    add_common_flags(parser, EXPORT_FLAGS)
    parser.add_argument(
        "--checkpoint",
        type=Path,
        help="RSL-RL checkpoint inside a saved Run containing export_contract.yaml.",
    )
    parser.add_argument(
        "--run",
        help=(
            "Run directory or 'latest'. Uses model_final.pt, else the highest rsl_rl/model_<iteration>.pt, "
            "and saved Run config for Task identity and trained settings. 'latest' requires --task."
        ),
    )
    parser.add_argument("--output", type=Path, help="Destination .uerlpol path.")
    parser.add_argument(
        "--robot-runtime",
        type=Path,
        help=(
            "Optional YAML file with the artifact robot_runtime segment. "
            "Defaults to the resolved Task RobotConfig."
        ),
    )
    return parser


@guard
def main(argv: list[str] | None = None) -> int:
    """Load a checkpoint and export a .uerlpol artifact offline via export_contract.yaml."""

    from uerl.core.config.manifest import capture_git_identity
    from uerl.policy.artifact import ArtifactMetadata, ArtifactTiming, RobotRuntime
    from uerl.tasks.registry import create_default_registry
    from uerl.training import (
        resolve_resume_checkpoint,
        resolve_run_directory,
        robot_runtime_from_config,
    )
    from uerl.training.export_contract import EXPORT_CONTRACT_FILENAME, load_export_contract

    parser = _parser()
    args, remaining = parser.parse_known_args(argv)
    if args.run is not None and args.checkpoint is not None:
        parser.error("--run cannot be combined with --checkpoint")
    if args.run is None and args.checkpoint is None:
        parser.error("one of --run or --checkpoint is required")
    if args.run == "latest" and args.task is None:
        parser.error("--task is required with --run latest because latest is selected within a Task")
    if args.run is None:
        checkpoint = args.checkpoint
        assert checkpoint is not None
        run_directory = find_run_directory_for_checkpoint(checkpoint)
    else:
        run_directory = resolve_run_directory(args.run, task_id=args.task)
        checkpoint = resolve_resume_checkpoint(run_directory, task_id=args.task)
    if not checkpoint.is_file():
        parser.error(f"checkpoint not found: {checkpoint}")
    print(f"[RUN] checkpoint={checkpoint}")

    direct_overrides = apply_common_flags(parser, args, parse_overrides(parser, remaining), EXPORT_FLAGS)
    direct_overrides.setdefault("worker.slot_count", "1")
    validate_saved_run_overrides(parser, direct_overrides, operation="export")
    run_config_source = load_run_config_source(args.task, run_directory, strict=True, checkpoint=checkpoint)
    resolved = run_config_source.resolve(direct_overrides)
    config = resolved.config
    if config.worker.slot_count != 1:
        parser.error("export uses one robot to build the artifact")

    contract_path = run_directory / EXPORT_CONTRACT_FILENAME if run_directory is not None else None
    if contract_path is None or not contract_path.is_file():
        raise ConfigError(
            "offline export requires export_contract.yaml in the Run directory; "
            "re-run training on the current version to generate one",
            code="EXPORT_CONTRACT_REQUIRED",
            path=str(contract_path) if contract_path is not None else str(checkpoint),
        )

    config_source = resolved.source_path or "task defaults"
    print(f"[RUN] config={config_source} run_hash={resolved.run_hash}")
    if args.output is None:
        assert run_directory is not None
        output = run_directory / "exported" / f"{config.task_id}.uerlpol"
    else:
        output = args.output

    if args.robot_runtime is None:
        robot_runtime = robot_runtime_from_config(config)
    else:
        if not args.robot_runtime.is_file():
            parser.error("--robot-runtime must point to an existing YAML file")
        try:
            runtime_payload = load_unique_yaml(args.robot_runtime.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, yaml.YAMLError, TypeError, ValueError) as exc:
            parser.error(f"cannot read --robot-runtime: {exc}")
        if not isinstance(runtime_payload, dict):
            parser.error("--robot-runtime must contain a YAML mapping")
        if any(not isinstance(key, str) for key in runtime_payload):
            parser.error("--robot-runtime mapping keys must be strings")
        robot_runtime = RobotRuntime.from_json(runtime_payload)

    registry = create_default_registry()
    registration = registry.resolve(config.task_id)
    task = registry.create_task(config.task_id, config.task)
    task.capabilities.require("export", allow_unknown=True)
    metadata = ArtifactMetadata(
        run_hash=resolved.run_hash,
        git_identity=dict(capture_git_identity()),
    )
    contract = load_export_contract(contract_path)
    if contract.task_id != config.task_id or contract.robot_id != registration.robot_id:
        raise ConfigError(
            f"export contract identity ({contract.task_id}, {contract.robot_id}) "
            f"does not match resolved Run ({config.task_id}, {registration.robot_id})",
            code="EXPORT_CONTRACT_MISMATCH",
            path=str(contract_path),
        )
    artifact = export_policy_offline(
        contract=contract,
        checkpoint=checkpoint,
        config=config,
        output=output,
        metadata=metadata,
        robot_runtime=robot_runtime,
        timing=ArtifactTiming(
            config.worker.physics_dt,
            config.worker.decimation[0],
            config.worker.decimation[1],
        ),
    )
    print(
        f"[VERIFY] export: task={artifact.task_id} robot={artifact.robot_id} "
        f"output={output} onnx_nbytes={len(artifact.onnx)} "
        f"path=onnx mode=offline shutdown=PASS"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
