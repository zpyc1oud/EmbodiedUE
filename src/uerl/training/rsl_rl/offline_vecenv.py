"""Reconstruct the RSL-RL actor from a saved Run, without a live DirectEnv."""

from __future__ import annotations

from collections.abc import Mapping
from pathlib import Path
from typing import Any

import torch
from rsl_rl.env import VecEnv
from rsl_rl.runners import OnPolicyRunner
from tensordict import TensorDict

from ...core.config import ResolvedRunConfig
from ...errors import ConfigError
from ..configuration import ENVIRONMENT_DEVICE
from ..export_contract import EXPORT_BINDING_KEY, ActorRecipe, ExportContract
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
    train_config = build_rsl_rl_train_config(config)
    if ActorRecipe.from_train_config(train_config) != contract.actor:
        raise ConfigError(
            "actor settings differ from the training export binding; restore the original Run config",
            code="EXPORT_CONTRACT_MISMATCH",
            path="actor",
        )
    payload = torch.load(checkpoint, map_location="cpu", weights_only=True)
    if not isinstance(payload, Mapping):
        raise ConfigError("expected a checkpoint mapping", code="INVALID_CHECKPOINT", path=str(checkpoint))
    for key in ("actor_state_dict", "infos"):
        if key not in payload:
            raise ConfigError("missing export checkpoint field", code="INVALID_CHECKPOINT", path=key)
    infos = payload["infos"]
    binding = infos.get(EXPORT_BINDING_KEY) if isinstance(infos, Mapping) else None
    if not isinstance(binding, str) or binding != contract.binding_sha256:
        raise ConfigError(
            "checkpoint export binding is missing or differs from export_contract.yaml; "
            "restore the matching pair from the original Run",
            code="EXPORT_CONTRACT_MISMATCH",
            path=f"infos.{EXPORT_BINDING_KEY}",
        )
    device = resolve_runner_device(config.runner.device)
    runner = OnPolicyRunner(_ContractVecEnv(contract, config), train_config, device=device)
    runner.alg.load(payload, {"actor": True}, strict=True)
    return runner
