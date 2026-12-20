"""Adapt the typed Direct environment to the pinned RSL-RL VecEnv contract."""

from __future__ import annotations

import math
from collections.abc import Mapping
from typing import Any

import torch
from rsl_rl.env import VecEnv
from tensordict import TensorDict

from ...core.direct.env import KineGenDirectEnv


class KineGenVecEnvWrapper(VecEnv):  # type: ignore[misc]  # rsl_rl.env.VecEnv is untyped
    """Expose one ``KineGenDirectEnv`` as a synchronized RSL-RL vector environment.

    The wrapper owns no Session or reset policy. ``KineGenDirectEnv`` remains the
    only component that advances physics, computes task math, and performs
    sparse per-Slot reset; this class only changes the external tensor envelope.
    """

    def __init__(self, direct_env: KineGenDirectEnv, cfg: dict[str, Any] | object | None = None) -> None:
        self._direct_env = direct_env
        self.cfg = cfg if cfg is not None else {}
        self.num_envs = direct_env.num_envs
        self.num_actions = direct_env.task.num_actions
        duration = direct_env.task.max_episode_duration_s
        self._timeout_counts_solver_steps = duration is not None and duration > 0.0
        self.max_episode_length = (
            math.ceil(duration / direct_env.physics_dt)
            if duration is not None and duration > 0.0
            else direct_env.task.max_episode_steps
        )
        self.device = direct_env.device

    @property
    def direct_env(self) -> KineGenDirectEnv:
        return self._direct_env

    @property
    def episode_length_buf(self) -> torch.Tensor:
        if self._timeout_counts_solver_steps:
            return self._direct_env.episode_solver_steps
        return self._direct_env.episode_length_buf

    @episode_length_buf.setter
    def episode_length_buf(self, value: torch.Tensor) -> None:
        if self._timeout_counts_solver_steps:
            self._direct_env.episode_solver_steps = value
        else:
            self._direct_env.episode_length_buf = value

    def get_observations(self) -> TensorDict:
        return self._to_tensor_dict(self._direct_env.get_observations())

    def step(self, actions: torch.Tensor) -> tuple[TensorDict, torch.Tensor, torch.Tensor, dict[str, Any]]:
        observations, rewards, terminated, truncated, info = self._direct_env.step(actions)
        episode_metrics = info.get("episode_metrics", {})
        extras = {
            "time_outs": truncated & ~terminated,
            "transition_dt": info["transition_dt"],
            "terminal_episode_length": info["terminal_episode_length"],
            "log": dict(episode_metrics) if isinstance(episode_metrics, Mapping) else {},
        }
        return self._to_tensor_dict(observations), rewards, terminated | truncated, extras

    def reset(self, *, seed: int | None = None) -> tuple[TensorDict, dict[str, Any]]:
        observations, info = self._direct_env.reset(seed=seed)
        return self._to_tensor_dict(observations), info

    def close(self, reason: str = "rsl_rl_vecenv_close") -> None:
        self._direct_env.close(reason)

    def _to_tensor_dict(self, observations: Mapping[str, torch.Tensor]) -> TensorDict:
        return TensorDict(dict(observations), batch_size=[self.num_envs], device=self.device)


__all__ = ["KineGenVecEnvWrapper"]
