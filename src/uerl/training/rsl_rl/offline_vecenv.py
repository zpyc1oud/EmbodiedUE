"""Reconstruct the RSL-RL actor from a saved Run, without a live DirectEnv."""

from __future__ import annotations

from pathlib import Path
from typing import Any

import torch
from rsl_rl.env import VecEnv
from rsl_rl.runners import OnPolicyRunner
from tensordict import TensorDict

from ...core.config import ResolvedRunConfig
from ...errors import ConfigError
from ..configuration import ENVIRONMENT_DEVICE
from ..export_contract import ExportContract
from .config import build_rsl_rl_train_config, resolve_runner_device


class _ContractVecEnv(VecEnv):  # type: ignore[misc]  # rsl_rl.env.VecEnv is untyped
    """Supply the pinned RSL constructor with the recorded batch-one observation layout."""

    num_envs = 1
    max_episode_length = 1
    device = ENVIRONMENT_DEVICE

    def __init__(self, contract: ExportContract, config: ResolvedRunConfig) -> None:
        self.cfg = config
        self.num_actions = contract.num_actions
        self._widths = contract.observation_group_widths

    def get_observations(self) -> TensorDict:
        return TensorDict(
            {
                name: torch.zeros((1, width), dtype=torch.float32, device=self.device)
                for name, width in self._widths.items()
            },
            batch_size=[1],
            device=self.device,
        )

    def step(self, actions: torch.Tensor) -> tuple[TensorDict, torch.Tensor, torch.Tensor, dict[str, Any]]:
        raise NotImplementedError("offline export environment does not step")


def load_actor_for_export(contract: ExportContract, config: ResolvedRunConfig, checkpoint: Path) -> OnPolicyRunner:
    """Load actor weights and normalization only, not a training continuation."""
    device = resolve_runner_device(config.runner.device)
    runner = OnPolicyRunner(_ContractVecEnv(contract, config), build_rsl_rl_train_config(config), device=device)
    try:
        runner.load(str(checkpoint), map_location=device, load_cfg={"actor": True})
    except KeyError as exc:
        if exc.args not in (("actor_state_dict",), ("infos",)):
            raise
        raise ConfigError("missing export checkpoint field", code="INVALID_CHECKPOINT", path=exc.args[0]) from exc
    return runner
