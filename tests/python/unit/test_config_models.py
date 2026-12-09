"""Consolidated Config unit tests: frozen models, root-relative paths, and versioned YAML snapshots."""

from __future__ import annotations

from dataclasses import FrozenInstanceError
from pathlib import Path

import pytest
import yaml

from uerl import (
    ConfigError,
    DirectTaskConfig,
    LaunchMode,
    LoggingConfig,
    ResolvedRunConfig,
    RslRlRunnerConfig,
    SessionConfig,
    WorkerConfig,
)
from uerl.core.config.canonical import to_jsonable
from uerl.core.config.paths import ConfigPathResolver
from uerl.core.config.snapshot import (
    RESOLVED_CONFIG_SCHEMA_VERSION,
    decode_worker_args,
    encode_worker_args,
    resolved_config_from_yaml,
    resolved_config_to_yaml,
)
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.tasks.phantomx import PHANTOMX_TERRAIN_TASK_ID
from uerl.training import build_run_config

pytestmark = pytest.mark.l1_fast


# ---------------------------------------------------------------------------
# Frozen model boundaries
# ---------------------------------------------------------------------------


def _resolved_config() -> ResolvedRunConfig:
    """Build a representative resolved model without invoking the Resolver."""

    return ResolvedRunConfig(
        task_id="example",
        task_version="1.0",
        session=SessionConfig(mode=LaunchMode.ATTACH),
        worker=WorkerConfig(environment_id="environment", robot_id="robot"),
        task=DirectTaskConfig(state_requirements=("state.value",)),
        runner=RslRlRunnerConfig(),
        logging=LoggingConfig(),
        normalized_hash="a" * 64,
    )


def test_config_partitions_are_frozen() -> None:
    """Keep resolved partitions immutable after construction."""

    config = _resolved_config()

    with pytest.raises(FrozenInstanceError):
        config.task_id = "changed"  # type: ignore[misc]

    with pytest.raises(FrozenInstanceError):
        config.session = SessionConfig()  # type: ignore[misc]


def test_nested_config_mappings_are_frozen() -> None:
    """Keep nested Config values stable after resolution."""

    source = {"limits": {"max_force": 1.0}}
    config = WorkerConfig(environment_config=source)
    source["limits"]["max_force"] = 2.0

    assert config.environment_config["limits"]["max_force"] == 1.0  # type: ignore[index]
    with pytest.raises(TypeError):
        config.environment_config["limits"]["max_force"] = 3.0  # type: ignore[index]


def test_session_is_one_partition_of_the_complete_config() -> None:
    """Keep session settings separate from Worker and runner settings."""

    config = _resolved_config()

    assert config.session.mode is LaunchMode.ATTACH
    # Worker spawn and Slot initialization, not a single socket read, set this budget.
    assert config.session.connect_timeout_s == 120.0
    assert config.session.request_timeout_s == 120.0
    assert config.worker.environment_id == "environment"
    assert config.worker.robot_asset_path == ""
    assert config.runner.device == "cpu"
    assert config.logging.run_directory.name == "runs"


# ---------------------------------------------------------------------------
# Canonical root-relative path identity & safety
# ---------------------------------------------------------------------------


def test_resolver_returns_logical_identity_and_absolute_read_path(tmp_path: Path) -> None:
    root = tmp_path / "configs"
    target = root / "robots" / "cartpole" / "robot.yaml"
    target.parent.mkdir(parents=True)
    _ = target.write_text("robot: true\n", encoding="utf-8")

    resolved = ConfigPathResolver(root).resolve("robots/cartpole/robot.yaml", path="robot.config_path")

    assert resolved.logical_path == "robots/cartpole/robot.yaml"
    assert resolved.absolute_path == target.resolve()


@pytest.mark.parametrize(
    "value",
    ["../robot.yaml", "/outside/robot.yaml", "C:/outside/robot.yaml", ""],
)
def test_resolver_rejects_non_root_relative_paths(tmp_path: Path, value: str) -> None:
    with pytest.raises(ConfigError, match="config path") as raised:
        ConfigPathResolver(tmp_path / "configs").resolve(value, path="robot.config_path")

    assert raised.value.code == "INVALID_CONFIG_PATH"
    assert raised.value.path == "robot.config_path"


def test_config_identity_is_independent_of_cwd(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    first = build_run_config(CARTPOLE_TASK_ID)
    monkeypatch.chdir(tmp_path)
    second = build_run_config(CARTPOLE_TASK_ID)

    assert first.normalized_hash == second.normalized_hash
    robot_config_path = first.worker.robot_config_path
    assert robot_config_path is not None
    assert robot_config_path == Path("cartpole")
    assert not robot_config_path.is_absolute()


def test_terrain_source_identity_is_logical() -> None:
    config = build_run_config(PHANTOMX_TERRAIN_TASK_ID)

    terrain_config_path = config.worker.terrain_config_path
    assert terrain_config_path is not None
    assert terrain_config_path == Path("phantomx/terrain_continuous.yaml")
    assert not terrain_config_path.is_absolute()


def test_resolver_rejects_symlink_escape(tmp_path: Path) -> None:
    root = tmp_path / "configs"
    root.mkdir()
    outside = tmp_path / "outside.yaml"
    _ = outside.write_text("robot: true\n", encoding="utf-8")
    link = root / "robot.yaml"
    try:
        link.symlink_to(outside)
    except (OSError, NotImplementedError) as exc:
        pytest.skip(f"symlink creation unavailable: {exc}")

    with pytest.raises(ConfigError, match="escapes") as raised:
        ConfigPathResolver(root).resolve("robot.yaml", path="robot.config_path")

    assert raised.value.code == "INVALID_CONFIG_PATH"


# ---------------------------------------------------------------------------
# Versioned YAML snapshots & worker arguments
# ---------------------------------------------------------------------------


def test_resolved_config_snapshot_round_trips_as_versioned_yaml() -> None:
    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={
            "worker.decimation": "[2, 5]",
            "worker.run_seed": "42",
            "task.rew_scale_alive": "0.75",
            "runner.parameters.hidden_dims": "[32, 16]",
            "session.worker_args": '["-project=demo.uproject", "-windowed"]',
        },
    )

    snapshot = resolved_config_to_yaml(config)
    envelope = yaml.safe_load(snapshot)

    assert envelope["schema_version"] == RESOLVED_CONFIG_SCHEMA_VERSION
    assert "resolved_config:" in snapshot
    assert resolved_config_from_yaml(snapshot) == to_jsonable(config)


@pytest.mark.parametrize(
    ("snapshot", "code"),
    [
        ("schema_version: 999\nresolved_config: {}\n", "UNSUPPORTED_RUN_CONFIG_SCHEMA"),
        ("schema_version: 1\nresolved_config: {}\nextra: true\n", "INVALID_RUN_CONFIG"),
        ("schema_version: 1\nresolved_config: {}\nschema_version: 1\n", "INVALID_RUN_CONFIG"),
        ("!!python/object/apply:os.system ['echo unsafe']", "INVALID_RUN_CONFIG"),
    ],
)
def test_resolved_config_yaml_rejects_unknown_or_unsafe_snapshot_shape(
    snapshot: str,
    code: str,
) -> None:
    with pytest.raises(ConfigError) as error:
        resolved_config_from_yaml(snapshot)

    assert error.value.code == code


def test_worker_argument_yaml_keeps_string_list_semantics_and_reads_legacy_json() -> None:
    encoded = encode_worker_args(["/tmp/Project.uproject", "-key=value with spaces"])

    assert decode_worker_args(encoded) == ["/tmp/Project.uproject", "-key=value with spaces"]
    assert decode_worker_args('["-legacy", "-args"]') == ["-legacy", "-args"]


@pytest.mark.parametrize("invalid", ["{}", "[1, true]", "[one, null]"])
def test_worker_argument_yaml_rejects_non_string_sequences(invalid: str) -> None:
    with pytest.raises(ConfigError, match="list of strings"):
        decode_worker_args(invalid)
