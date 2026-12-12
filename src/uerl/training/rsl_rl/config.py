"""RSL-RL configuration translation and algorithm-override helpers."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from typing import Any, cast

from ...core.config import ResolvedRunConfig

_DEFAULT_ACTOR_CLASS = "rsl_rl.models.mlp_model:MLPModel"
_DEFAULT_CRITIC_CLASS = "rsl_rl.models.mlp_model:MLPModel"
_DEFAULT_DISTRIBUTION_CLASS = "rsl_rl.modules.distribution:GaussianDistribution"
_DEFAULT_PPO_CLASS = "rsl_rl.algorithms.ppo:PPO"

_DEBUG_ALGORITHM_OVERRIDES: dict[str, str] = {
    _DEFAULT_PPO_CLASS: "uerl.training.rsl_rl.debug_ppo:DebugPPO",
    "uerl.training.rsl_rl.time_aware_ppo:TimeAwarePPO": "uerl.training.rsl_rl.debug_ppo:DebugTimeAwarePPO",
}


def resolve_runner_device(device: str) -> str:
    """Resolve ``auto`` to ``cuda:0`` when PyTorch CUDA is available, else ``cpu``."""

    if device == "auto":
        import torch

        return "cuda:0" if torch.cuda.is_available() else "cpu"
    return device


def _task_name(task_id: str) -> str:
    return task_id.lower().replace("-", "_").replace(":", "_")


def build_rsl_rl_train_config(config: ResolvedRunConfig) -> dict[str, Any]:
    """Translate typed Python runner settings into one fresh RSL-RL config."""

    parameters = cast(Mapping[str, Any], config.runner.parameters)
    raw_hidden_dims = parameters.get("hidden_dims", (32, 32))
    hidden_dims = tuple(cast(Sequence[int], raw_hidden_dims))
    task_name = _task_name(config.task_id)
    raw_obs_groups = cast(
        Mapping[str, Sequence[str]],
        parameters.get("obs_groups", {"actor": ["policy"], "critic": ["policy"]}),
    )
    obs_groups = {name: list(values) for name, values in raw_obs_groups.items()}
    train_config: dict[str, Any] = {
        "seed": config.worker.run_seed,
        "num_steps_per_env": config.runner.rollout_length,
        "save_interval": int(parameters.get("save_interval", 50)),
        "experiment_name": str(parameters.get("experiment_name", task_name)),
        "run_name": str(parameters.get("run_name", task_name)),
        "obs_groups": obs_groups,
        "actor": {
            "class_name": str(parameters.get("actor_class_name", _DEFAULT_ACTOR_CLASS)),
            "hidden_dims": hidden_dims,
            "activation": str(parameters.get("activation", "elu")),
            "obs_normalization": bool(parameters.get("obs_normalization", False)),
            "distribution_cfg": {
                "class_name": _DEFAULT_DISTRIBUTION_CLASS,
                "init_std": float(parameters.get("init_std", 1.0)),
            },
        },
        "critic": {
            "class_name": str(parameters.get("critic_class_name", _DEFAULT_CRITIC_CLASS)),
            "hidden_dims": hidden_dims,
            "activation": str(parameters.get("activation", "elu")),
            "obs_normalization": bool(parameters.get("obs_normalization", False)),
        },
        "algorithm": {
            "class_name": str(parameters.get("algorithm_class_name", _DEFAULT_PPO_CLASS)),
            "num_learning_epochs": int(parameters.get("num_learning_epochs", 5)),
            "num_mini_batches": int(parameters.get("num_mini_batches", 4)),
            "clip_param": float(parameters.get("clip_param", 0.2)),
            "gamma": float(parameters.get("gamma", 0.99)),
            "lam": float(parameters.get("lam", 0.95)),
            "learning_rate": float(parameters.get("learning_rate", 1.0e-3)),
            "entropy_coef": float(parameters.get("entropy_coef", 0.01)),
            "desired_kl": float(parameters.get("desired_kl", 0.01)),
            "rnd_cfg": parameters.get("rnd_cfg"),
            "symmetry_cfg": parameters.get("symmetry_cfg"),
        },
        "check_for_nan": bool(parameters.get("check_for_nan", True)),
    }
    if config.task.reference_dt_s is not None:
        train_config["algorithm"]["reference_dt_s"] = config.task.reference_dt_s
    return train_config


def apply_rsl_rl_runtime_overrides(train_config: dict[str, Any], *, debug_enabled: bool) -> dict[str, Any]:
    """Apply debug or fast-path PPO class-name overrides to an RSL-RL train config."""

    if debug_enabled:
        algorithm_name = train_config["algorithm"]["class_name"]
        if algorithm_name not in _DEBUG_ALGORITHM_OVERRIDES:
            raise ValueError("training debug supports the pinned PPO and TimeAwarePPO algorithms")
        for model_name in ("actor", "critic"):
            if train_config[model_name]["class_name"] != _DEFAULT_ACTOR_CLASS:
                raise ValueError("training debug requires the pinned MLPModel actor and critic")
        train_config["algorithm"]["class_name"] = _DEBUG_ALGORITHM_OVERRIDES[algorithm_name]
    elif train_config["algorithm"]["class_name"] == _DEFAULT_PPO_CLASS:
        train_config["algorithm"]["class_name"] = "uerl.training.rsl_rl.fast_ppo:FastPPO"
    return train_config
