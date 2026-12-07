"""Parity and checkpoint tests for Stage 1B FastPPO, TimeAwarePPO, and logger aggregation."""

from __future__ import annotations

import copy
from typing import Any, cast
from unittest.mock import patch

import pytest
import torch
from rsl_rl.algorithms import PPO
from rsl_rl.models import MLPModel
from rsl_rl.storage import RolloutStorage
from tensordict import TensorDict

from uerl.training.rsl_rl.fast_ppo import FastPPO
from uerl.training.rsl_rl.runner import aggregate_episode_extras
from uerl.training.rsl_rl.time_aware_ppo import TimeAwarePPO


def _build_models_and_storage(
    device: str, *, num_envs: int = 16, num_steps: int = 8
) -> tuple[MLPModel, MLPModel, RolloutStorage, TensorDict]:
    obs = TensorDict(
        {
            "policy": torch.randn(num_envs, 12, device=device),
            "critic": torch.randn(num_envs, 16, device=device),
        },
        [num_envs],
        device=device,
    )
    groups = {"actor": ["policy"], "critic": ["critic"]}
    actor = MLPModel(
        obs,
        groups,
        "actor",
        4,
        hidden_dims=[32, 16],
        activation="elu",
        obs_normalization=True,
        distribution_cfg={"class_name": "rsl_rl.modules.distribution:GaussianDistribution", "init_std": 0.4},
    ).to(device)
    critic = MLPModel(
        obs,
        groups,
        "critic",
        1,
        hidden_dims=[32, 16],
        activation="elu",
        obs_normalization=True,
    ).to(device)
    storage = RolloutStorage("rl", num_envs, num_steps, obs, [4], device)
    return actor, critic, storage, obs


def _fill_rollout(
    alg: PPO,
    obs_seq: list[TensorDict],
    rewards: list[torch.Tensor],
    dones: list[torch.Tensor],
    timeouts: list[torch.Tensor],
    dts: list[float],
) -> None:
    alg.storage.clear()
    with torch.inference_mode():
        for idx, step_obs in enumerate(obs_seq):
            alg.act(step_obs)
            alg.process_env_step(
                step_obs,
                rewards[idx],
                dones[idx],
                {"time_outs": timeouts[idx], "transition_dt": dts[idx]},
            )
        alg.compute_returns(obs_seq[-1])


def _devices() -> list[str]:
    devices = ["cpu"]
    if torch.cuda.is_available():
        devices.append("cuda:0")
    return devices


@pytest.mark.parametrize("device", _devices())
@pytest.mark.parametrize("alg_kind", ["ppo", "time_aware"])
@pytest.mark.parametrize("schedule", ["adaptive", "fixed"])
def test_fast_ppo_and_time_aware_ppo_update_parity(
    device: str, alg_kind: str, schedule: str
) -> None:
    """FastPPO (including CUDA Graph replay) matches upstream PPO losses and weights."""

    num_envs, num_steps = 16, 8
    torch.manual_seed(17)
    ref_actor, ref_critic, ref_storage, _ = _build_models_and_storage(
        device, num_envs=num_envs, num_steps=num_steps
    )
    fast_actor = copy.deepcopy(ref_actor)
    fast_critic = copy.deepcopy(ref_critic)
    fast_storage = RolloutStorage(
        "rl",
        num_envs,
        num_steps,
        TensorDict(
            {
                "policy": torch.zeros(num_envs, 12, device=device),
                "critic": torch.zeros(num_envs, 16, device=device),
            },
            [num_envs],
            device=device,
        ),
        [4],
        device,
    )

    desired_kl = 0.01 if schedule == "adaptive" else None
    common_kwargs: dict[str, Any] = {
        "num_learning_epochs": 3,
        "num_mini_batches": 4,
        "clip_param": 0.2,
        "gamma": 0.99,
        "lam": 0.95,
        "value_loss_coef": 1.0,
        "entropy_coef": 0.01,
        "learning_rate": 1e-3,
        "desired_kl": desired_kl,
        "schedule": schedule,
        "device": device,
    }
    if alg_kind == "ppo":
        ref_alg: PPO = PPO(ref_actor, ref_critic, ref_storage, **common_kwargs)
        fast_alg: PPO = FastPPO(fast_actor, fast_critic, fast_storage, **common_kwargs)
    else:

        class _RefTimeAware(TimeAwarePPO):
            def update(self) -> dict[str, float]:
                losses = cast(dict[str, float], PPO.update(self))
                self._time_factors.clear()
                return losses

        ref_alg = _RefTimeAware(ref_actor, ref_critic, ref_storage, reference_dt_s=0.02, **common_kwargs)
        fast_alg = TimeAwarePPO(fast_actor, fast_critic, fast_storage, reference_dt_s=0.02, **common_kwargs)

    for iter_idx in range(2):
        if iter_idx == 1:
            ref_alg.actor.obs_normalization = False
            ref_alg.critic.obs_normalization = False
            fast_alg.actor.obs_normalization = False
            fast_alg.critic.obs_normalization = False

        obs_seq = [
            TensorDict(
                {
                    "policy": torch.randn(num_envs, 12, device=device),
                    "critic": torch.randn(num_envs, 16, device=device),
                },
                [num_envs],
                device=device,
            )
            for _ in range(num_steps)
        ]
        rews = [torch.randn(num_envs, device=device) for _ in range(num_steps)]
        dones = [torch.rand(num_envs, device=device) > 0.8 for _ in range(num_steps)]
        timeouts = [d & (torch.rand(num_envs, device=device) > 0.5) for d in dones]
        dts = [0.005 + 0.005 * (i % 4) for i in range(num_steps)]

        torch.manual_seed(100 + iter_idx)
        _fill_rollout(ref_alg, obs_seq, rews, dones, timeouts, dts)
        torch.manual_seed(100 + iter_idx)
        _fill_rollout(fast_alg, obs_seq, rews, dones, timeouts, dts)

        perm = torch.randperm(num_envs * num_steps, device=device)
        with patch("torch.randperm", return_value=perm):
            ref_losses = ref_alg.update()
        with patch("torch.randperm", return_value=perm):
            fast_losses = fast_alg.update()

        assert fast_losses.keys() == ref_losses.keys()
        for key in ref_losses:
            assert fast_losses[key] == pytest.approx(ref_losses[key], abs=1e-5, rel=1e-5)
        assert fast_alg.learning_rate == pytest.approx(ref_alg.learning_rate, abs=1e-6, rel=1e-5)
        for p_ref, p_fast in zip(ref_alg.actor.parameters(), fast_alg.actor.parameters(), strict=True):
            torch.testing.assert_close(p_fast, p_ref, atol=1e-5, rtol=1e-5)
        for p_ref, p_fast in zip(ref_alg.critic.parameters(), fast_alg.critic.parameters(), strict=True):
            torch.testing.assert_close(p_fast, p_ref, atol=1e-5, rtol=1e-5)


@pytest.mark.parametrize("device", _devices())
def test_fast_ppo_checkpoint_save_and_load_roundtrip(device: str) -> None:
    """FastPPO serializes scalar float LR and loads checkpoints from both FastPPO and upstream PPO."""

    actor1, critic1, storage1, obs1 = _build_models_and_storage(device)
    alg1 = FastPPO(actor1, critic1, storage1, num_learning_epochs=2, num_mini_batches=2, device=device)
    _fill_rollout(
        alg1,
        [obs1] * 8,
        [torch.ones(16, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [0.02] * 8,
    )
    alg1.update()
    saved = alg1.save()
    saved["iter"] = 1
    assert isinstance(saved["optimizer_state_dict"]["param_groups"][0]["lr"], float)

    actor2, critic2, storage2, obs2 = _build_models_and_storage(device)
    alg2 = FastPPO(actor2, critic2, storage2, num_learning_epochs=2, num_mini_batches=2, device=device)
    assert alg2.load(saved, None, strict=True) is True
    assert isinstance(alg2.learning_rate, float)
    assert alg2.learning_rate == pytest.approx(alg1.learning_rate)

    # Also verify upstream PPO checkpoint loads cleanly into FastPPO and runs update().
    actor3, critic3, storage3, obs3 = _build_models_and_storage(device)
    upstream = PPO(actor3, critic3, storage3, num_learning_epochs=2, num_mini_batches=2, device=device)
    _fill_rollout(
        upstream,
        [obs3] * 8,
        [torch.ones(16, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [0.02] * 8,
    )
    upstream.update()
    up_saved = upstream.save()
    up_saved["iter"] = 1
    assert alg2.load(up_saved, None, strict=True) is True
    _fill_rollout(
        alg2,
        [obs2] * 8,
        [torch.ones(16, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [torch.zeros(16, dtype=torch.bool, device=device)] * 8,
        [0.02] * 8,
    )
    losses = alg2.update()
    assert all(torch.isfinite(torch.tensor(v)) for v in losses.values())


def test_aggregate_episode_extras_matches_rsl_rl_logger() -> None:
    """CPU pre-aggregation matches upstream Logger.log element-weighted torch.cat means."""

    extras: list[dict[str, Any]] = [
        {
            "phantomx/v": torch.tensor([1.0, 2.0, 3.0, 4.0]),
            "Episode_Reward/a": 2.5,
            "zero_d": torch.tensor(1.25),
        },
        {
            "phantomx/v": torch.tensor([5.0, 6.0]),
            "Episode_Reward/a": torch.tensor([4.5, 5.5]),
            "zero_d": torch.tensor([2.75, 4.0]),
            "rare": 9.0,
        },
    ]
    aggregated = aggregate_episode_extras(extras)

    expected: dict[str, float] = {}
    for key in {k for ep_info in extras for k in ep_info}:
        infotensor = torch.tensor([], dtype=torch.float32)
        for ep_info in extras:
            if key not in ep_info:
                continue
            item = ep_info[key]
            if not isinstance(item, torch.Tensor):
                item = torch.Tensor([item])
            if len(item.shape) == 0:
                item = item.unsqueeze(0)
            infotensor = torch.cat((infotensor, item.to("cpu", dtype=torch.float32)))
        expected[key] = float(torch.mean(infotensor).item())

    assert aggregated.keys() == expected.keys()
    for key, val in expected.items():
        assert aggregated[key] == pytest.approx(val, abs=1e-6, rel=1e-6)
