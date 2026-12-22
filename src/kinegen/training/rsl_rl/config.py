from __future__ import annotations

from collections.abc import Mapping, Sequence
from typing import Any, Literal, cast

from ...core.config import ResolvedRunConfig
from ..configuration import DEFAULT_MLP_CLASS, resolve_training_algorithm

_DEFAULT_DISTRIBUTION_CLASS = "rsl_rl.modules.distribution:GaussianDistribution"


def resolve_runner_device(device: str) -> str:
    if device == "auto":
        import torch

        return "cuda:0" if torch.cuda.is_available() else "cpu"
    return device


def _task_name(task_id: str) -> str:
    return task_id.lower().replace("-", "_").replace(":", "_")


def build_rsl_rl_train_config(
    config: ResolvedRunConfig, *, mode: Literal["configured", "train", "debug"] = "configured"
) -> dict[str, Any]:
    algorithm = resolve_training_algorithm(config, debug_enabled=mode == "debug")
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
            "class_name": str(parameters.get("actor_class_name", DEFAULT_MLP_CLASS)),
            "hidden_dims": hidden_dims,
            "activation": str(parameters.get("activation", "elu")),
            "obs_normalization": bool(parameters.get("obs_normalization", False)),
            "distribution_cfg": {
                "class_name": _DEFAULT_DISTRIBUTION_CLASS,
                "init_std": float(parameters.get("init_std", 1.0)),
            },
        },
        "critic": {
            "class_name": str(parameters.get("critic_class_name", DEFAULT_MLP_CLASS)),
            "hidden_dims": hidden_dims,
            "activation": str(parameters.get("activation", "elu")),
            "obs_normalization": bool(parameters.get("obs_normalization", False)),
        },
        "algorithm": {
            "class_name": algorithm.configured if mode == "configured" else algorithm.effective,
            "num_learning_epochs": int(parameters.get("num_learning_epochs", 5)),
            "num_mini_batches": int(parameters.get("num_mini_batches", 4)),
            "clip_param": float(parameters.get("clip_param", 0.2)),
            "gamma": float(parameters.get("gamma", 0.99)),
            "lam": float(parameters.get("lam", 0.95)),
            "learning_rate": float(parameters.get("learning_rate", 1.0e-3)),
            "entropy_coef": float(parameters.get("entropy_coef", 0.01)),
            "value_loss_coef": float(parameters.get("value_loss_coef", 1.0)),
            "use_clipped_value_loss": bool(parameters.get("use_clipped_value_loss", True)),
            "schedule": str(parameters.get("schedule", "adaptive")),
            "desired_kl": float(parameters.get("desired_kl", 0.01)),
            "max_grad_norm": float(parameters.get("max_grad_norm", 1.0)),
            "rnd_cfg": parameters.get("rnd_cfg"),
            "symmetry_cfg": parameters.get("symmetry_cfg"),
        },
        "check_for_nan": bool(parameters.get("check_for_nan", True)),
    }
    if algorithm.reference_dt_s is not None:
        train_config["algorithm"]["reference_dt_s"] = algorithm.reference_dt_s
    return train_config
