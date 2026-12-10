"""Reward manager: weight × term with per-term episode sums."""

from __future__ import annotations

import math
from collections.abc import Callable, Mapping
from dataclasses import replace
from typing import Any, cast

import torch

from uerl.core.config.robot import RobotSpec
from uerl.core.direct.types import StepContext, TerminationResult
from uerl.core.mdp.prepare import prepare_term_params
from uerl.core.mdp.terms import RewardCfg, RewTermCfg
from uerl.errors import ConfigError

from .base import ManagerBase, ResettableTerm

# Episode metric keys match Isaac Lab's RewardManager extras prefix so training
# dashboards and ticket-28 PhantomX metric migration stay character-stable.
_EPISODE_REWARD_PREFIX = "Episode_Reward/"


class _PreparedRewardTerm:
    """One assembled reward term with resolved params."""

    __slots__ = ("name", "func", "weight", "params", "consumes_terminations", "time_mode")

    def __init__(
        self,
        name: str,
        func: Callable[..., torch.Tensor],
        weight: float,
        params: dict[str, Any],
        *,
        consumes_terminations: bool,
        time_mode: str,
    ) -> None:
        self.name = name
        self.func = func
        self.weight = weight
        self.params = params
        self.consumes_terminations = consumes_terminations
        self.time_mode = time_mode


class RewardManager(ManagerBase):
    """Combine named reward terms as ``weight × value``.

    Transition terms apply once. Rate terms scale from their reference interval
    to the completed physical control interval in :class:`StepContext`.
    """

    def __init__(
        self,
        cfg: RewardCfg,
        spec: RobotSpec,
        *,
        batch_size: int,
        device: str | torch.device,
    ) -> None:
        if not cfg.terms:
            raise ConfigError(
                "RewardCfg.terms must not be empty",
                code="CONFIG_OUT_OF_RANGE",
                path="terms",
            )
        reference_dt_s = cfg.reference_dt_s
        if reference_dt_s is not None and (not math.isfinite(reference_dt_s) or reference_dt_s <= 0.0):
            raise ConfigError(
                "reward reference_dt_s must be finite and positive",
                code="CONFIG_OUT_OF_RANGE",
                path="reference_dt_s",
            )
        self._spec = spec
        self._reference_dt_s = reference_dt_s
        self._term_cfgs: dict[str, RewTermCfg] = {}
        prepared: list[_PreparedRewardTerm] = []
        seen: set[str] = set()
        for name, term_cfg in cfg.terms.items():
            if not name:
                raise ConfigError(
                    "reward term names must be non-empty",
                    code="CONFIG_OUT_OF_RANGE",
                    path="terms",
                )
            if name in seen:
                raise ConfigError(
                    f"duplicate reward term name {name!r}",
                    code="CONFIG_OUT_OF_RANGE",
                    path=f"terms.{name}",
                )
            seen.add(name)
            prepared.append(_prepare_term(name, term_cfg, spec))
            self._term_cfgs[name] = term_cfg
        if reference_dt_s is None and any(term.time_mode == "rate" for term in prepared):
            raise ConfigError(
                "rate reward requires reference_dt_s",
                code="CONFIG_OUT_OF_RANGE",
                path="reference_dt_s",
            )
        self._terms = tuple(prepared)
        self._terms_by_name = {term.name: term for term in self._terms}
        self.capture_step_values = False
        self.debug_step_values: Mapping[str, torch.Tensor] | None = None
        self._term_names = list(self._terms_by_name.keys())
        torch_device = torch.device(device)
        self._episode_sums = {name: torch.zeros(batch_size, device=torch_device) for name in self._term_names}

    @property
    def active_terms(self) -> list[str]:
        """Return ordered active reward term names."""

        return list(self._term_names)

    def get_term_cfg(self, term_name: str) -> RewTermCfg:
        """Return the configuration of ``term_name``."""

        cfg = self._term_cfgs.get(term_name)
        if cfg is None:
            raise ConfigError(
                f"unknown reward term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        return cfg

    def set_term_cfg(self, term_name: str, cfg: RewTermCfg) -> None:
        """Replace the configuration of ``term_name`` and refresh its runtime term."""

        if term_name not in self._terms_by_name:
            raise ConfigError(
                f"unknown reward term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        weight = float(cfg.weight)
        if not math.isfinite(weight):
            raise ConfigError(
                f"reward weight for {term_name!r} must be finite, got {cfg.weight!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}.weight",
            )
        if cfg.time_mode == "rate" and self._reference_dt_s is None:
            raise ConfigError(
                "rate reward requires reference_dt_s",
                code="CONFIG_OUT_OF_RANGE",
                path="reference_dt_s",
            )
        updated = _prepare_term(term_name, cfg, self._spec)
        self._term_cfgs[term_name] = cfg
        self._terms = tuple(updated if term.name == term_name else term for term in self._terms)
        self._terms_by_name[term_name] = updated

    def term_weight(self, name: str) -> float:
        """Return the current weight of a named reward term."""

        term = self._terms_by_name.get(name)
        if term is None:
            raise ConfigError(
                f"unknown reward term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}",
            )
        return float(term.weight)

    def set_term_weight(self, name: str, weight: float) -> None:
        """Update a named reward term's weight in place (e.g. from curriculum)."""

        term = self._terms_by_name.get(name)
        if term is None:
            raise ConfigError(
                f"unknown reward term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}",
            )
        value = float(weight)
        if not math.isfinite(value):
            raise ConfigError(
                f"reward weight for {name!r} must be finite, got {weight!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}.weight",
            )
        term.weight = value
        self._term_cfgs[name] = replace(self._term_cfgs[name], weight=value)

    def set_term_param(self, term_name: str, param_name: str, value: Any) -> None:
        """Update a named reward term's parameter (or ``weight``) in place."""

        if param_name == "weight":
            self.set_term_weight(term_name, float(value))
            return
        term = self._terms_by_name.get(term_name)
        if term is None:
            raise ConfigError(
                f"unknown reward term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        term.params[param_name] = value
        updated_params = dict(self._term_cfgs[term_name].params)
        updated_params[param_name] = value
        self._term_cfgs[term_name] = replace(self._term_cfgs[term_name], params=updated_params)

    def term_step_values(
        self,
        ctx: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor]:
        """Return per-term ``weight × value`` for the current step."""

        values: dict[str, torch.Tensor] = {}
        for term in self._terms:
            if term.consumes_terminations:
                kwargs = dict(term.params)
                kwargs["terminations"] = terminations
                raw_value = term.func(ctx, **kwargs)
            else:
                raw_value = term.func(ctx, **term.params)
            value = raw_value * term.weight
            if term.time_mode == "rate":
                if self._reference_dt_s is None or ctx.transition_dt is None:
                    raise ValueError("rate reward requires reference_dt_s and transition_dt")
                value = value * (ctx.transition_dt / self._reference_dt_s)
            values[term.name] = value
        return values

    def compute(
        self,
        ctx: StepContext,
        terminations: TerminationResult,
    ) -> torch.Tensor:
        """Return per-row total reward; accumulate episode sums for logging."""

        rows = ctx.episode_steps.shape[0]
        parts = self.term_step_values(ctx, terminations)
        self.debug_step_values = parts if self.capture_step_values else None
        total = torch.zeros(rows, device=ctx.episode_steps.device, dtype=torch.float32)
        slot_ids = ctx.slot_ids
        if slot_ids is None or ctx._all_slots_contiguous:
            for name, value in parts.items():
                sums = self._episode_sums[name]
                if sums.shape[0] == rows:
                    sums.add_(value)
                else:
                    sums[:rows].add_(value)
                total.add_(value)
        else:
            for name, value in parts.items():
                self._episode_sums[name][slot_ids] += value
                total.add_(value)
        return total

    def episode_log(self, reset_mask: torch.Tensor) -> Mapping[str, float]:
        """Mean per-term episode sum over rows marked finished (pre-reset)."""

        if reset_mask.dtype != torch.bool:
            raise ConfigError(
                "reset_mask must be a boolean tensor",
                code="CONFIG_OUT_OF_RANGE",
                path="reset_mask",
            )
        if not bool(reset_mask.any()):
            return {}
        finished = {
            f"{_EPISODE_REWARD_PREFIX}{name}": float(sums[reset_mask].mean().item())
            for name, sums in self._episode_sums.items()
        }
        return finished

    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        """Return pre-reset episode reward logs, zero episode sums, and reset stateful terms."""

        if mask is None:
            extras: dict[str, Any] = {}
            if self._episode_sums:
                full_mask = torch.ones_like(next(iter(self._episode_sums.values())), dtype=torch.bool)
                extras = dict(self.episode_log(full_mask))
                for sums in self._episode_sums.values():
                    sums.zero_()
                for term in self._terms:
                    if isinstance(term.func, ResettableTerm):
                        term.func.reset(full_mask)
            return extras
        if mask.dtype != torch.bool:
            raise ConfigError(
                "reset mask must be a boolean tensor",
                code="CONFIG_OUT_OF_RANGE",
                path="mask",
            )
        extras = dict(self.episode_log(mask))
        for sums in self._episode_sums.values():
            sums[mask] = 0.0
        for term in self._terms:
            if isinstance(term.func, ResettableTerm):
                term.func.reset(mask)
        return extras


def _prepare_term(name: str, term_cfg: RewTermCfg, spec: RobotSpec) -> _PreparedRewardTerm:
    params = prepare_term_params(dict(term_cfg.params), spec)
    func = cast(Callable[..., torch.Tensor], term_cfg.func)
    return _PreparedRewardTerm(
        name=name,
        func=func,
        weight=float(term_cfg.weight),
        params=params,
        consumes_terminations=bool(term_cfg.consumes_terminations),
        time_mode=term_cfg.time_mode,
    )


__all__ = ["RewardManager"]
