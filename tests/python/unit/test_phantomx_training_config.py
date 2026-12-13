"""Verify the canonical PhantomX training configuration."""

from __future__ import annotations

from dataclasses import replace
from pathlib import Path

import pytest
import torch

from uerl.core.config.models import DirectTaskConfig
from uerl.tasks.phantomx import (
    PHANTOMX_FEET,
    PHANTOMX_TASK_ID,
    PhantomXTaskConfig,
    create_phantomx_registration,
    load_phantomx_training_config,
)
from uerl.tasks.phantomx.registration import create_phantomx_curriculum_manager
from uerl.training import build_run_config
from uerl.training.runner import run_training


def test_phantomx_uses_isaac_lab_physics_and_control_range() -> None:
    """Run PhantomX at 200 Hz with the configured inclusive frame range."""

    config = load_phantomx_training_config()

    assert config.worker.physics_dt == pytest.approx(0.005)
    assert config.worker.decimation == (1, 7)
    assert config.worker.physics_dt * config.worker.decimation[0] == pytest.approx(0.005)
    assert config.worker.physics_dt * config.worker.decimation[1] == pytest.approx(0.035)


def test_phantomx_50hz_training_uses_time_equivalent_runner_and_action_smoothing() -> None:
    """Preserve the validated 30 Hz physical horizons while controlling at 50 Hz."""

    config = load_phantomx_training_config()

    assert config.runner.rollout_length == 40
    assert config.runner.parameters["gamma"] == pytest.approx(0.99 ** (30 / 50))
    assert config.runner.parameters["lam"] == pytest.approx(0.95 ** (30 / 50))
    assert config.task.action_rate_l2_weight == pytest.approx(-0.01)


def test_phantomx_preserves_episode_horizon_without_a_stall_gate() -> None:
    """Keep the 20 s timeout while letting slow motion continue."""

    config = load_phantomx_training_config()
    control_dt_min = config.worker.physics_dt * config.worker.decimation[0]
    control_dt_max = config.worker.physics_dt * config.worker.decimation[1]

    assert config.task.max_episode_duration_s == pytest.approx(20.0)
    assert config.task.reference_dt_s == pytest.approx(0.02)
    assert control_dt_min == pytest.approx(0.005)
    assert control_dt_max == pytest.approx(0.035)
    assert not hasattr(config.task, "progress_grace_steps")
    assert not hasattr(config.task, "min_forward_progress_at_grace")


def test_phantomx_observation_contract_removes_base_contact_but_keeps_terrain_inputs() -> None:
    config = load_phantomx_training_config()
    observations = {(item.type.value, item.target) for item in config.robot_config.observations}

    assert ("contact", "base_link") not in observations
    assert {("contact", foot) for foot in PHANTOMX_FEET} <= observations
    assert {("contact_force", body) for body in ("base_link", *PHANTOMX_FEET)} <= observations
    assert {("terrain_height", "base_link"), ("ground_clearance", "base_link")} <= observations


def test_phantomx_command_speeds_do_not_exceed_the_flat_ground_target() -> None:
    """Cap random route speeds at the validated 0.5 m/s flat-ground target."""

    command = load_phantomx_training_config().task.command

    assert (command.initial_speed_min, command.initial_speed_max) == pytest.approx((0.4, 0.5))
    assert (command.post_turn_speed_min, command.post_turn_speed_max) == pytest.approx((0.4, 0.5))


def test_phantomx_direct_task_defaults_to_the_20_second_horizon() -> None:
    assert PhantomXTaskConfig().max_episode_duration_s == pytest.approx(20.0)


def test_ac_py_unit_phantomx_002_training_uses_physical_time_ppo_objective() -> None:
    from uerl.tasks.cartpole import CARTPOLE_TASK_ID
    from uerl.training import build_rsl_rl_train_config

    phantomx = build_rsl_rl_train_config(build_run_config(PHANTOMX_TASK_ID))
    cartpole = build_rsl_rl_train_config(build_run_config(CARTPOLE_TASK_ID))

    assert phantomx["algorithm"]["class_name"] == "uerl.training.rsl_rl.time_aware_ppo:TimeAwarePPO"
    assert phantomx["algorithm"]["reference_dt_s"] == pytest.approx(0.02)
    assert cartpole["algorithm"]["class_name"] == "rsl_rl.algorithms.ppo:PPO"
    assert "reference_dt_s" not in cartpole["algorithm"]


def test_ac_py_unit_phantomx_003_old_objective_checkpoint_rejected_before_worker(tmp_path: Path) -> None:
    """Old robust models cannot silently resume into the physical-time objective."""

    old_checkpoint = tmp_path / "old.pt"
    torch.save({"infos": {"uerl_curriculum": {}}}, old_checkpoint)
    config = build_run_config(PHANTOMX_TASK_ID)
    config = replace(config, runner=replace(config.runner, checkpoint=old_checkpoint))

    with pytest.raises(ValueError, match="same objective"):
        run_training(config)


def test_phantomx_direct_task_preserves_disabled_timeout() -> None:
    assert PhantomXTaskConfig.from_direct(DirectTaskConfig(max_episode_steps=0)).max_episode_duration_s is None


def test_flat_phantomx_registration_uses_256_slot_shared_map() -> None:
    config = load_phantomx_training_config()

    assert config.worker.slot_count == 256
    assert config.worker.environment_id == "uerl.environment.shared_world"
    assert config.worker.terrain_config == {}


def test_phantomx_walk_uses_authored_map_and_command_curriculum() -> None:
    flat = create_phantomx_registration()
    assert flat.session_config.map_path == "/Game/Maps/NewMap"
    assert flat.curriculum_factory is create_phantomx_curriculum_manager
