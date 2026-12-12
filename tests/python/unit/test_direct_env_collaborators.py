"""Unit tests for DirectEnvLedger, env_transition helpers, and converged task config parsing."""

from __future__ import annotations

import pytest
import torch

from uerl.core.config.training_spec import parse_task_with_reward_section
from uerl.core.direct.env_ledger import DirectEnvLedger
from uerl.core.direct.env_transition import move_state_batch, validate_step_actions
from uerl.core.direct.types import StateBatch
from uerl.errors import ConfigError, SessionError
from uerl.tasks.cartpole.config import CartPoleRewardCfg, CartPoleTaskConfig


def test_direct_env_ledger_tracks_steps_resets_and_terrain_levels() -> None:
    """DirectEnvLedger advances counters, resets masked rows, and updates terrain levels."""

    ledger = DirectEnvLedger(
        num_envs=3,
        device=torch.device("cpu"),
        resolved_config=None,
        curriculum_manager=None,
        initial_terrain_level=None,
    )
    ledger.bind_action_dim(2)

    elapsed = ledger.advance_step(step_decimation=2)
    assert torch.equal(ledger.episode_length_buf, torch.tensor([1, 1, 1], dtype=torch.long))
    assert torch.equal(ledger.episode_solver_steps, torch.tensor([2, 2, 2], dtype=torch.int64))
    assert torch.allclose(elapsed, torch.full((3,), 2.0 / 60.0, dtype=torch.float64))

    mask = torch.tensor([True, False, True], dtype=torch.bool)
    next_actions = torch.ones((3, 2), dtype=torch.float32)
    next_dt = torch.full((3,), 0.5, dtype=torch.float32)
    ledger.episode_return.fill_(5.0)
    ledger.reset_masked(mask, next_policy_actions=next_actions, next_action_interval_dt=next_dt)

    assert torch.equal(ledger.episode_length_buf, torch.tensor([0, 1, 0], dtype=torch.long))
    assert torch.equal(ledger.episode_solver_steps, torch.tensor([0, 2, 0], dtype=torch.int64))
    assert torch.equal(ledger.episode_return, torch.tensor([0.0, 5.0, 0.0], dtype=torch.float32))
    assert torch.equal(next_actions[0], torch.zeros(2))
    assert torch.equal(next_actions[1], torch.ones(2))
    assert next_dt[0].item() == pytest.approx(ledger.min_control_dt)
    assert next_dt[1].item() == pytest.approx(0.5)

    ledger.apply_terrain_event_levels({"terrain_levels": [{"slot_id": 1, "level": 4}]})
    assert ledger.terrain_levels.tolist() == [0, 4, 0]

    with pytest.raises(SessionError, match="invalid Slot level"):
        ledger.apply_terrain_event_levels({"terrain_levels": [{"slot_id": 9, "level": 1}]})


def test_direct_env_ledger_random_state_roundtrip() -> None:
    """Decimation RNG checkpoint state restores cleanly and rejects malformed payloads."""

    ledger = DirectEnvLedger(
        num_envs=2,
        device=torch.device("cpu"),
        resolved_config=None,
        curriculum_manager=None,
        initial_terrain_level=None,
    )
    saved = ledger.random_state_dict()
    ledger.load_random_state_dict(saved)

    with pytest.raises(ValueError, match="random state fields are invalid"):
        ledger.load_random_state_dict({"wrong_key": torch.zeros(1, dtype=torch.uint8)})


def test_validate_step_actions_and_move_state_batch() -> None:
    """Action validation rejects bad shapes/NaN, and move_state_batch honors clone_local."""

    device = torch.device("cpu")
    valid = validate_step_actions(torch.zeros((2, 3)), num_envs=2, num_actions=3, device=device)
    assert valid.shape == (2, 3)

    with pytest.raises(ValueError, match="num_envs"):
        validate_step_actions(torch.zeros((3, 1)), num_envs=2, num_actions=1, device=device)
    with pytest.raises(ValueError, match="finite"):
        validate_step_actions(torch.tensor([[float("nan")], [0.0]]), num_envs=2, num_actions=1, device=device)

    values = {"x": torch.tensor([1.0, 2.0])}
    batch = StateBatch(
        values=values,
        state_valid=torch.tensor([True, True]),
        slot_fault_code=torch.zeros(2, dtype=torch.int32),
        episode_index=torch.zeros(2, dtype=torch.int64),
    )
    cloned = move_state_batch(batch, device=device, clone_local=True)
    shared = move_state_batch(batch, device=device, clone_local=False)
    assert cloned.values["x"].data_ptr() != values["x"].data_ptr()
    assert shared.values["x"].data_ptr() == values["x"].data_ptr()


def test_parse_task_with_reward_section_blocks_flattened_yaml_keys() -> None:
    """Converged configspec parser rejects runtime-flattened reward keys smuggled into YAML."""

    payload = {
        "max_episode_steps": 300,
        "slot_fault_reward": -2.0,
        "max_cart_position": 3.0,
        "pole_angle_limit": 1.5,
        "action_clip": 1.0,
        "rew_scale_alive": 99.0,
        "reward": {
            "alive": 1.0,
            "terminated": -2.0,
            "pole_position": -1.0,
            "cart_velocity": -0.01,
            "pole_velocity": -0.005,
        },
    }
    with pytest.raises(ConfigError) as exc_info:
        parse_task_with_reward_section(
            payload,
            task_cls=CartPoleTaskConfig,
            reward_cls=CartPoleRewardCfg,
            reward_field_map={"alive": "rew_scale_alive"},
            runtime_defaults={"state_requirements": (), "action_schema": (), "parameters": {}},
        )
    assert exc_info.value.code == "CONFIG_UNKNOWN_KEY"
    assert exc_info.value.path == "task.rew_scale_alive"
