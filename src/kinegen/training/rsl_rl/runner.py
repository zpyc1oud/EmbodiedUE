"""Persist generic curriculum state with RSL-RL checkpoints."""

from __future__ import annotations

import logging
from collections.abc import Callable, Collection, Mapping, Sequence
from typing import Any, Protocol, runtime_checkable

import torch
from rsl_rl.runners import OnPolicyRunner

from ...core.config import ResolvedRunConfig
from ...core.config.snapshot import CHECKPOINT_CONFIG_KEY, resolved_config_to_yaml
from ..export_contract import EXPORT_BINDING_KEY
from .time_aware_ppo import PHANTOMX_PHYSICAL_TIME_OBJECTIVE, TimeAwarePPO
from .vecenv import KineGenVecEnvWrapper

_LOG = logging.getLogger(__name__)

_CURRICULUM_CHECKPOINT_KEY = "kinegen_curriculum"
_DIRECT_ENV_RANDOM_STATE_KEY = "kinegen_direct_env_random"
_TRAINING_OBJECTIVE_KEY = "kinegen_training_objective"
TRAINING_OPTIONS_KEY = "kinegen_training_options"


@runtime_checkable
class _RandomStateProvider(Protocol):
    def random_state_dict(self) -> Mapping[str, object]: ...


@runtime_checkable
class _RandomStateRestorer(Protocol):
    def load_random_state_dict(self, state: Mapping[str, object]) -> None: ...


def _defines_method(obj: object, name: str) -> bool:
    return any(name in cls.__dict__ for cls in type(obj).__mro__)


def aggregate_episode_extras(ep_extras: Sequence[Mapping[str, Any]]) -> dict[str, float]:
    sums: dict[str, float] = {}
    counts: dict[str, int] = {}
    for ep_info in ep_extras:
        for key, value in ep_info.items():
            if isinstance(value, torch.Tensor):
                count = int(value.numel())
                if count == 0:
                    continue
                total = float(value.detach().to(dtype=torch.float64).sum().item())
            else:
                count = 1
                total = float(value)
            sums[key] = sums.get(key, 0.0) + total
            counts[key] = counts.get(key, 0) + count
    return {key: sums[key] / counts[key] for key in sums if counts[key] > 0}


class KineGenOnPolicyRunner(OnPolicyRunner):  # type: ignore[misc]  # rsl_rl OnPolicyRunner is untyped
    """Own curriculum checkpoints and finish local training logs."""

    env: KineGenVecEnvWrapper
    training_options: Mapping[str, object] | None = None
    resolved_config: ResolvedRunConfig | None = None
    export_binding_sha256: str | None = None

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, **kwargs)
        if self.logger.log_dir is not None:
            algorithm = type(self.alg)
            print(f"[ALGORITHM] actual={algorithm.__module__}:{algorithm.__qualname__}")
        orig_log: Callable[..., None] = self.logger.log

        def _fast_log(*log_args: Any, **log_kwargs: Any) -> None:
            if self.logger.writer is not None and self.logger.ep_extras:
                aggregated = aggregate_episode_extras(self.logger.ep_extras)
                self.logger.ep_extras = [
                    {
                        key: torch.tensor([value], dtype=torch.float32, device=self.logger.device)
                        for key, value in aggregated.items()
                    }
                ]
            orig_log(*log_args, **log_kwargs)

        self.logger.log = _fast_log

    def learn(self, num_learning_iterations: int, init_at_random_ep_len: bool = False) -> None:
        try:
            super().learn(num_learning_iterations, init_at_random_ep_len=init_at_random_ep_len)
        except BaseException as train_error:
            try:
                self._close_tensorboard()
            except BaseException as close_error:
                message = f"TensorBoard close also failed: {close_error!r}"
                train_error.add_note(message)
                _LOG.warning(message)
            raise
        else:
            self._close_tensorboard()

    def _close_tensorboard(self) -> None:
        writer = self.logger.writer
        if writer is not None and self.logger.logger_type == "tensorboard":
            writer.close()

    def save(self, path: str, infos: dict[str, object] | None = None) -> None:
        checkpoint_infos = dict(infos) if infos is not None else {}
        if self.export_binding_sha256 is None:
            checkpoint_infos.pop(EXPORT_BINDING_KEY, None)
        else:
            checkpoint_infos[EXPORT_BINDING_KEY] = self.export_binding_sha256
        if self.resolved_config is not None:
            checkpoint_infos[CHECKPOINT_CONFIG_KEY] = resolved_config_to_yaml(self.resolved_config)
        if self.training_options is not None:
            checkpoint_infos[TRAINING_OPTIONS_KEY] = dict(self.training_options)
        if isinstance(self.alg, TimeAwarePPO):
            checkpoint_infos[_TRAINING_OBJECTIVE_KEY] = PHANTOMX_PHYSICAL_TIME_OBJECTIVE
        curriculum_state = self.env.direct_env.curriculum_state_dict()
        if curriculum_state:
            checkpoint_infos[_CURRICULUM_CHECKPOINT_KEY] = curriculum_state
        if _defines_method(self.env.direct_env, "random_state_dict") and isinstance(
            self.env.direct_env, _RandomStateProvider
        ):
            random_state = self.env.direct_env.random_state_dict()
            if random_state:
                checkpoint_infos[_DIRECT_ENV_RANDOM_STATE_KEY] = random_state
        super().save(path, checkpoint_infos or None)

    def load(
        self,
        path: str,
        load_cfg: dict[str, object] | None = None,
        strict: bool = True,
        map_location: str | None = None,
        restore_curriculum: bool = True,
        skip_curriculum_terms: Collection[str] = (),
    ) -> dict[str, object]:
        infos = super().load(path, load_cfg=load_cfg, strict=strict, map_location=map_location)
        if restore_curriculum and isinstance(infos, Mapping) and _CURRICULUM_CHECKPOINT_KEY in infos:
            state = infos[_CURRICULUM_CHECKPOINT_KEY]
            if not isinstance(state, Mapping):
                raise ValueError("checkpoint curriculum state must be a mapping")
            self.env.direct_env.load_curriculum_state_dict(
                {name: term for name, term in state.items() if name not in skip_curriculum_terms}
            )
        if isinstance(infos, Mapping) and _DIRECT_ENV_RANDOM_STATE_KEY in infos:
            state = infos[_DIRECT_ENV_RANDOM_STATE_KEY]
            if not isinstance(state, Mapping):
                raise ValueError("checkpoint DirectEnv random state must be a mapping")
            if not (
                _defines_method(self.env.direct_env, "load_random_state_dict")
                and isinstance(self.env.direct_env, _RandomStateRestorer)
            ):
                raise ValueError("checkpoint contains DirectEnv random state but the environment cannot restore it")
            self.env.direct_env.load_random_state_dict(state)
        return dict(infos) if isinstance(infos, Mapping) else {}

    def freeze_observation_normalization(self) -> None:
        self.alg.actor.obs_normalization = False
        self.alg.critic.obs_normalization = False


__all__ = ["KineGenOnPolicyRunner", "aggregate_episode_extras"]
