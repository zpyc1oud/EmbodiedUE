"""Reject-path coverage for PhantomX training and terrain configspec migration."""

from __future__ import annotations

from pathlib import Path

import pytest

from uerl import ConfigError
from uerl.core.config.terrain_spec import parse_terrain_config
from uerl.tasks.phantomx.config import (
    DEFAULT_PHANTOMX_TRAINING_CONFIG,
    load_phantomx_discrete_terrain_config,
    load_phantomx_terrain_config,
    load_phantomx_training_config,
    parse_phantomx_training_config,
)


def test_terrain_parser_materializes_walkable_collision_default() -> None:
    """Canonical terrain config includes the default collision policy."""

    parsed = parse_terrain_config(
        {
            "num_levels": 1,
            "cell_size": [2.0, 2.0],
            "border_width": 0.0,
            "tiers": [
                {
                    "level": 0,
                    "primitive": "plane",
                    "seed": "0",
                    "platform_width": 0.0,
                    "params": {},
                }
            ],
        }
    )

    assert parsed["physics_collision"] is True


@pytest.mark.parametrize(
    ("replacement", "path", "code"),
    [
        ("learning_rate: -1", "runner.parameters.learning_rate", "CONFIG_OUT_OF_RANGE"),
        ("rollout_length: 0", "runner.rollout_length", "CONFIG_OUT_OF_RANGE"),
        ("init_std: 0", "runner.parameters.init_std", "CONFIG_OUT_OF_RANGE"),
        ("device: ''", "runner.device", "CONFIG_OUT_OF_RANGE"),
        ("initial_speed_min: -0.1", "task.command.initial_speed_min", "CONFIG_OUT_OF_RANGE"),
        ("promotion_success_rate: 1.5", "task.curriculum.promotion_success_rate", "CONFIG_OUT_OF_RANGE"),
        ("action_clip: 0", "task.action_clip", "CONFIG_OUT_OF_RANGE"),
        ("spacing_x_m: 0", "worker.layout.spacing_x_m", "CONFIG_OUT_OF_RANGE"),
        ("hidden_dims: []", "runner.parameters.hidden_dims", "CONFIG_OUT_OF_RANGE"),
        ("obs_normalization: 1", "runner.parameters.obs_normalization", "CONFIG_TYPE_MISMATCH"),
    ],
)
def test_phantomx_yaml_rejection_paths(replacement: str, path: str, code: str) -> None:
    originals = {
        "learning_rate: -1": "learning_rate: 0.0003",
        "rollout_length: 0": "rollout_length: 40",
        "init_std: 0": "init_std: 0.25",
        "device: ''": "device: auto",
        "initial_speed_min: -0.1": "initial_speed_min: 0.4",
        "promotion_success_rate: 1.5": "promotion_success_rate: 0.6",
        "action_clip: 0": "action_clip: 1.0",
        "spacing_x_m: 0": "spacing_x_m: 1.5",
        "hidden_dims: []": "hidden_dims: [128, 128, 128]",
    }
    base = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
    if replacement == "obs_normalization: 1":
        document = base.replace(
            "    init_std: 0.25",
            "    init_std: 0.25\n    obs_normalization: 1",
        )
    else:
        document = base.replace(originals[replacement], replacement)

    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))

    assert raised.value.code == code
    assert raised.value.path == path


def test_phantomx_yaml_rejects_inverted_command_range() -> None:
    document = (
        DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
        .replace(
            "initial_speed_min: 0.4",
            "initial_speed_min: 0.9",
        )
        .replace(
            "initial_speed_max: 0.5",
            "initial_speed_max: 0.5",
        )
    )
    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))
    assert raised.value.code == "CONFIG_OUT_OF_RANGE"
    assert raised.value.path == "task.command"


def test_phantomx_yaml_rejects_curriculum_window_order() -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8").replace(
        "minimum_episodes: 128",
        "minimum_episodes: 600",
    )
    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))
    assert raised.value.code == "CONFIG_OUT_OF_RANGE"
    assert raised.value.path == "task.curriculum.minimum_episodes"


def test_phantomx_yaml_rejects_unknown_task_key() -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8").replace(
        "  action_clip: 1.0\n",
        "  action_clip: 1.0\n  typo: true\n",
    )
    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))
    assert raised.value.code == "CONFIG_UNKNOWN_KEY"
    assert raised.value.path == "task.typo"


def test_phantomx_yaml_rejects_root_extra_and_missing_file(tmp_path: Path) -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8") + "\nextra: 1\n"
    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))
    assert raised.value.code == "CONFIG_UNKNOWN_KEY"
    assert raised.value.path == "extra"

    missing = tmp_path / "missing_phantomx.yaml"
    with pytest.raises(ConfigError) as missing_raised:
        load_phantomx_training_config(missing)
    assert missing_raised.value.code == "CONFIG_NOT_FOUND"


def test_phantomx_terrain_rejects_inverted_noise_range(tmp_path: Path) -> None:
    path = tmp_path / "bad_terrain.yaml"
    path.write_text(
        "num_levels: 1\n"
        "cell_size: [2.0, 2.0]\n"
        "border_width: 0.0\n"
        "tiers:\n"
        "  - level: 0\n"
        "    primitive: heightfield\n"
        "    seed: '1'\n"
        "    platform_width: 0.5\n"
        "    params:\n"
        "      noise_range: [0.2, -0.1]\n"
        "      noise_step: 0.01\n"
        "      horizontal_scale: 0.4\n"
        "      vertical_scale: 0.01\n"
        "      downsampled_scale: 0.9\n",
        encoding="utf-8",
    )
    with pytest.raises(ConfigError) as raised:
        load_phantomx_terrain_config(path)
    assert raised.value.code == "CONFIG_OUT_OF_RANGE"
    assert raised.value.path == "tiers[0].params.noise_range"


def test_phantomx_discrete_terrain_rejects_inverted_grid_height_range(tmp_path: Path) -> None:
    path = tmp_path / "bad_boxes.yaml"
    path.write_text(
        "num_levels: 1\n"
        "cell_size: [2.0, 2.0]\n"
        "border_width: 0.0\n"
        "tiers:\n"
        "  - level: 0\n"
        "    primitive: boxes\n"
        "    seed: '1'\n"
        "    platform_width: 0.5\n"
        "    params:\n"
        "      grid_width: 0.4\n"
        "      grid_height_range: [0.2, 0.01]\n"
        "      holes: false\n"
        "      generator: random_grid\n"
        "      difficulty: 0.0\n",
        encoding="utf-8",
    )
    with pytest.raises(ConfigError) as raised:
        load_phantomx_discrete_terrain_config(path)
    assert raised.value.code == "CONFIG_OUT_OF_RANGE"
    assert raised.value.path == "tiers[0].params.grid_height_range"


@pytest.mark.parametrize(
    "changes",
    [
        {"yaw_rate_min: -0.5": "yaw_rate_min: 0.6"},
        {
            "heading_command: true": "heading_command: false",
            "standing_probability: 0.1": "standing_probability: 0.9",
            "turn_in_place_probability: 0.0": "turn_in_place_probability: 0.2",
        },
        {"turn_in_place_probability: 0.0": "turn_in_place_probability: 0.2"},
    ],
)
def test_command_mixture_rejects_unreachable_distribution(changes: dict[str, str]) -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
    for old, new in changes.items():
        document = document.replace(old, new)
    with pytest.raises(ConfigError) as error:
        parse_phantomx_training_config(document)
    assert error.value.path == "task.command"


def test_direct_command_yaml_materializes_selected_distribution() -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
    document = document.replace("heading_command: true", "heading_command: false")
    document = document.replace("turn_in_place_probability: 0.0", "turn_in_place_probability: 0.2")
    cfg = parse_phantomx_training_config(document)
    assert cfg.task.command.heading_command is False
    assert cfg.task.command.turn_in_place_probability == 0.2
    assert (cfg.task.command.yaw_rate_min, cfg.task.command.yaw_rate_max) == (-0.5, 0.5)


def test_uniform_velocity_yaml_accepts_signed_planar_ranges() -> None:
    from uerl.tasks.phantomx.config import PhantomXCommandSampling

    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
    document = document.replace("sampling: staged", "sampling: uniform_velocity")
    document = document.replace("initial_speed_min: 0.4", "initial_speed_min: -1.0")
    document = document.replace("lateral_speed_min: 0.0", "lateral_speed_min: -1.0")
    document = document.replace("lateral_speed_max: 0.0", "lateral_speed_max: 1.0")
    cfg = parse_phantomx_training_config(document)
    assert cfg.task.command.sampling is PhantomXCommandSampling.UNIFORM_VELOCITY
    assert cfg.task.command.initial_speed_min == -1.0
    assert cfg.task.command.lateral_speed_min == -1.0


@pytest.mark.parametrize(
    "changes",
    [
        {"lateral_speed_min: 0.0": "lateral_speed_min: 1.0"},
        {"lateral_speed_max: 0.0": "lateral_speed_max: 1.0"},
        {
            "sampling: staged": "sampling: uniform_velocity",
            "heading_command: true": "heading_command: false",
            "turn_in_place_probability: 0.0": "turn_in_place_probability: 0.2",
        },
    ],
)
def test_uniform_command_invalid_ranges_and_mixtures_are_rejected(changes: dict[str, str]) -> None:
    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8")
    for old, new in changes.items():
        document = document.replace(old, new)
    with pytest.raises(ConfigError) as error:
        parse_phantomx_training_config(document)
    assert error.value.path == "task.command"


@pytest.mark.parametrize(
    ("removed_line", "path"),
    [
        ("    standing_probability: 0.1\n", "task.command.standing_probability"),
        ("    window_episodes: 512\n", "task.curriculum.window_episodes"),
        ("    lin_vel_b: 0.05\n", "task.observation_noise.lin_vel_b"),
        ("    static_friction_min: 0.7\n", "task.events.static_friction_min"),
    ],
)
def test_phantomx_yaml_requires_all_subconfig_fields_despite_python_defaults(
    removed_line: str,
    path: str,
) -> None:
    """YAML loading still rejects omitted sub-config keys even though runtime configs have defaults."""

    document = DEFAULT_PHANTOMX_TRAINING_CONFIG.read_text(encoding="utf-8").replace(removed_line, "")
    with pytest.raises(ConfigError) as raised:
        parse_phantomx_training_config(document, source=str(DEFAULT_PHANTOMX_TRAINING_CONFIG))
    assert raised.value.code == "CONFIG_MISSING_FIELD"
    assert raised.value.path == path
