"""Termination manager wrapping ``combine_termination_terms``."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from typing import Any, cast

import torch

from uerl.core.config.robot import RobotSpec
from uerl.core.direct.termination import TerminationTerm, combine_termination_terms
from uerl.core.direct.types import StepContext, TerminationResult
from uerl.core.mdp.prepare import prepare_term_params
from uerl.core.mdp.terms import DoneTermCfg, TerminationCfg
from uerl.errors import ConfigError

from .base import ManagerBase


class TerminationManager(ManagerBase):
    """Evaluate parameterized termination terms via the existing combiner."""

    def __init__(self, cfg: TerminationCfg, spec: RobotSpec) -> None:
        if not cfg.terms:
            raise ConfigError(
                "TerminationCfg.terms must not be empty",
                code="CONFIG_OUT_OF_RANGE",
                path="terms",
            )
        self._spec = spec
        self._term_cfgs: dict[str, DoneTermCfg] = {}
        self._funcs_by_name: dict[str, Callable[..., torch.Tensor]] = {}
        self._params_by_name: dict[str, dict[str, Any]] = {}
        self._terms_by_name: dict[str, TerminationTerm] = {}
        for name, term_cfg in cfg.terms.items():
            if not name:
                raise ConfigError(
                    "termination term names must be non-empty",
                    code="CONFIG_OUT_OF_RANGE",
                    path="terms",
                )
            self._term_cfgs[name] = term_cfg
            self._build_term(name, term_cfg)
        self._term_names = list(cfg.terms.keys())
        self._sync_tuples()
        self._terminated_buf: torch.Tensor | None = None
        self._truncated_buf: torch.Tensor | None = None
        self._term_dones: dict[str, torch.Tensor] = {}

    def _build_term(self, name: str, term_cfg: DoneTermCfg) -> None:
        params = prepare_term_params(dict(term_cfg.params), self._spec)
        func = cast(Callable[..., torch.Tensor], term_cfg.func)
        self._funcs_by_name[name] = func
        self._params_by_name[name] = params

        def _evaluate(
            context: StepContext,
            *,
            _func: Callable[..., torch.Tensor] = func,
            _params: dict[str, Any] = params,
        ) -> torch.Tensor:
            return _func(context, **_params)

        self._terms_by_name[name] = TerminationTerm(
            name=name,
            time_out=term_cfg.time_out,
            evaluate=_evaluate,
        )

    def _sync_tuples(self) -> None:
        self._terms = tuple(self._terms_by_name[name] for name in self._term_names)
        self._funcs = tuple(self._funcs_by_name[name] for name in self._term_names)

    @property
    def active_terms(self) -> list[str]:
        """Return ordered active termination term names."""

        return list(self._term_names)

    @property
    def dones(self) -> torch.Tensor:
        """Return the net termination signal (``terminated | time_outs``) from the latest ``compute``."""

        return self.terminated | self.time_outs

    @property
    def terminated(self) -> torch.Tensor:
        """Return the failure/terminal signal from the latest ``compute``."""

        if self._terminated_buf is None:
            raise RuntimeError("TerminationManager.terminated accessed before compute()")
        return self._terminated_buf

    @property
    def time_outs(self) -> torch.Tensor:
        """Return the timeout/truncation signal from the latest ``compute``."""

        if self._truncated_buf is None:
            raise RuntimeError("TerminationManager.time_outs accessed before compute()")
        return self._truncated_buf

    def get_term(self, name: str) -> torch.Tensor:
        """Return the latest boolean activation tensor for termination term ``name``."""

        if name not in self._term_cfgs:
            raise ConfigError(
                f"unknown termination term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}",
            )
        value = self._term_dones.get(name)
        if value is None:
            raise RuntimeError(f"TerminationManager.get_term({name!r}) accessed before compute()")
        return value

    def get_term_cfg(self, term_name: str) -> DoneTermCfg:
        """Return the configuration of ``term_name``."""

        cfg = self._term_cfgs.get(term_name)
        if cfg is None:
            raise ConfigError(
                f"unknown termination term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        return cfg

    def set_term_cfg(self, term_name: str, cfg: DoneTermCfg) -> None:
        """Replace the configuration of ``term_name`` and rebuild its evaluator."""

        if term_name not in self._term_cfgs:
            raise ConfigError(
                f"unknown termination term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        self._term_cfgs[term_name] = cfg
        self._build_term(term_name, cfg)
        self._sync_tuples()

    def set_term_param(self, term_name: str, param_name: str, value: Any) -> None:
        """Update a named termination term's parameter in place."""

        params = self._params_by_name.get(term_name)
        if params is None:
            raise ConfigError(
                f"unknown termination term {term_name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{term_name}",
            )
        params[param_name] = value
        updated_params = dict(self._term_cfgs[term_name].params)
        updated_params[param_name] = value
        self._term_cfgs[term_name] = replace(self._term_cfgs[term_name], params=updated_params)

    def compute(self, ctx: StepContext) -> TerminationResult:
        """Retain combiner semantics: failures vs timeouts and per-term reasons."""

        result = combine_termination_terms(self._terms, ctx)
        if (
            self._terminated_buf is not None
            and self._terminated_buf.shape == result.terminated.shape
            and self._terminated_buf.device == result.terminated.device
        ):
            self._terminated_buf.copy_(result.terminated)
        else:
            self._terminated_buf = result.terminated.clone()
        if (
            self._truncated_buf is not None
            and self._truncated_buf.shape == result.truncated.shape
            and self._truncated_buf.device == result.truncated.device
        ):
            self._truncated_buf.copy_(result.truncated)
        else:
            self._truncated_buf = result.truncated.clone()
        for name, val in result.reason.items():
            existing = self._term_dones.get(name)
            if existing is not None and existing.shape == val.shape and existing.device == val.device:
                existing.copy_(val)
            else:
                self._term_dones[name] = val.clone()
        return result

    def reset(self, mask: torch.Tensor | None = None) -> None:
        """Clear cached termination flags and reset stateful termination terms."""

        if mask is None:
            if self._terminated_buf is not None:
                self._terminated_buf.zero_()
            if self._truncated_buf is not None:
                self._truncated_buf.zero_()
            for val in self._term_dones.values():
                val.zero_()
            full_mask = (
                torch.ones_like(self._terminated_buf, dtype=torch.bool) if self._terminated_buf is not None else None
            )
            for func in self._funcs:
                reset_fn = getattr(func, "reset", None)
                if callable(reset_fn):
                    reset_fn(full_mask)
            return
        if mask.dtype != torch.bool:
            raise ConfigError(
                "reset mask must be a boolean tensor",
                code="CONFIG_OUT_OF_RANGE",
                path="mask",
            )
        if self._terminated_buf is not None and self._terminated_buf.shape == mask.shape:
            self._terminated_buf[mask] = False
        if self._truncated_buf is not None and self._truncated_buf.shape == mask.shape:
            self._truncated_buf[mask] = False
        for val in self._term_dones.values():
            if val.shape == mask.shape:
                val[mask] = False
        for func in self._funcs:
            reset_fn = getattr(func, "reset", None)
            if callable(reset_fn):
                reset_fn(mask)


__all__ = ["TerminationManager"]
