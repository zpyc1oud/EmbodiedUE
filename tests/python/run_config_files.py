"""Helpers for constructing versioned Run config fixtures."""

from __future__ import annotations

from collections.abc import Mapping
from pathlib import Path
from typing import Any

import yaml

from uerl import ResolvedRunConfig, SessionConfig
from uerl.core.config import DirectTaskConfig, LaunchMode, LoggingConfig, RslRlRunnerConfig, WorkerConfig
from uerl.core.config.snapshot import RESOLVED_CONFIG_SCHEMA_VERSION


def write_resolved_config(run_directory: Path, payload: Mapping[str, object]) -> Path:
    """Write a complete-shape YAML fixture from a JSON-like config mapping."""

    run_directory.mkdir(parents=True, exist_ok=True)
    path = run_directory / "resolved_config.yaml"
    envelope: dict[str, Any] = {
        "schema_version": RESOLVED_CONFIG_SCHEMA_VERSION,
        "resolved_config": dict(payload),
    }
    path.write_text(
        yaml.safe_dump(envelope, allow_unicode=True, default_flow_style=False, sort_keys=False),
        encoding="utf-8",
    )
    return path


def build_training_config(run_directory: Path) -> ResolvedRunConfig:
    """Build a resolved Config suitable for mocked lifecycle tests."""

    return ResolvedRunConfig(
        task_id="Example-Task-v0",
        task_version="1.0",
        session=SessionConfig(mode=LaunchMode.ATTACH),
        worker=WorkerConfig(environment_id="environment", robot_id="robot", run_seed=7),
        task=DirectTaskConfig(state_requirements=("state.value",)),
        runner=RslRlRunnerConfig(
            rollout_length=16,
            max_iterations=7,
            checkpoint=run_directory / "custom.pt",
            parameters={"max_iterations": 999, "experiment_name": "example"},
        ),
        logging=LoggingConfig(run_directory=run_directory),
        normalized_hash="a" * 64,
    )
