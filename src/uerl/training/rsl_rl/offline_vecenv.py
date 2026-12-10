"""Offline RSL-RL VecEnv stub confined inside the rsl_rl adapter package."""

from __future__ import annotations

from collections.abc import Mapping
from typing import Any


def build_offline_export_vec_env(
    *,
    direct_env_stub: object,
    config: object,
    num_actions: int,
    observation_group_widths: Mapping[str, int],
    device: str,
) -> Any:
    """Build a minimal ``rsl_rl.env.VecEnv`` implementing only the observation-shape surface."""

    import torch
    from rsl_rl.env import VecEnv
    from tensordict import TensorDict

    class _OfflineExportVecEnv(VecEnv):  # type: ignore[misc]  # rsl_rl.env.VecEnv is untyped
        def __init__(self) -> None:
            self.direct_env = direct_env_stub
            self.cfg = config
            self.num_envs = 1
            self.num_actions = num_actions
            self.max_episode_length = 1
            self.device = device

        def get_observations(self) -> TensorDict:
            return TensorDict(
                {
                    name: torch.zeros((1, width), dtype=torch.float32, device=self.device)
                    for name, width in observation_group_widths.items()
                },
                batch_size=[1],
                device=self.device,
            )

        def step(self, actions: torch.Tensor) -> tuple[TensorDict, torch.Tensor, torch.Tensor, dict[str, Any]]:
            del actions
            raise NotImplementedError("offline export environment does not step")

        def reset(self, *, seed: int | None = None) -> tuple[TensorDict, dict[str, Any]]:
            del seed
            return self.get_observations(), {}

    return _OfflineExportVecEnv()
