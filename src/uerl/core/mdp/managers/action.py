"""Two-phase action manager: process once per control step, re-apply per physics frame.

``process`` evaluates the compiled action plan and caches the physical command.
``applied`` returns that cached batch without re-evaluating the plan — matching
the UE provider contract of re-applying the same command each physics substep
rather than recomputing it.
"""

from __future__ import annotations

from typing import Any

import torch

from uerl.core.config.robot import RobotSpec
from uerl.core.direct.types import PhysicalCommandBatch
from uerl.core.mdp.compile_action import compile_action_plan
from uerl.core.mdp.executor import ActionPlanExecutor
from uerl.core.mdp.plan import ActionPlan
from uerl.core.mdp.terms import ActionCfg, ActionTermCfg
from uerl.errors import ConfigError

from .base import ManagerBase


class ActionManager(ManagerBase):
    """Cache decoded commands only; scoring terms read raw actions from StepContext."""

    def __init__(self, cfg: ActionCfg, spec: RobotSpec) -> None:
        self._term_names: list[str] = list(cfg.terms.keys())
        self._term_cfgs: dict[str, ActionTermCfg] = dict(cfg.terms)
        self._plan = compile_action_plan(cfg, spec)
        self._executor = ActionPlanExecutor(self._plan)
        slice_widths = {op.output: op.width for op in self._plan.ops if op.op == "slice"}
        self._action_term_dim: list[int] = [slice_widths[f"{name}.raw"] for name in self._term_names]
        self._commands: PhysicalCommandBatch | None = None

    @property
    def active_terms(self) -> list[str]:
        """Return ordered active action term names."""

        return list(self._term_names)

    @property
    def plan(self) -> ActionPlan:
        """Return the compiled plan object that export must ship unchanged."""

        return self._plan

    @property
    def total_action_dim(self) -> int:
        """Return total policy action width across all action terms."""

        return self._plan.policy_width

    @property
    def policy_width(self) -> int:
        """Return total policy action width (alias for ``total_action_dim``)."""

        return self._plan.policy_width

    @property
    def action_term_dim(self) -> list[int]:
        """Return per-term action widths in ``active_terms`` order."""

        return list(self._action_term_dim)

    def get_term_cfg(self, name: str) -> ActionTermCfg:
        """Return the declarative ``ActionTermCfg`` for ``name``."""

        term = self._term_cfgs.get(name)
        if term is None:
            raise ConfigError(
                f"unknown action term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}",
            )
        return term

    def process(self, policy_actions: torch.Tensor) -> PhysicalCommandBatch:
        """Control-step decode: run the plan once and cache the command batch."""

        self._commands = self._executor.execute(policy_actions)
        return self._commands

    def applied(self) -> PhysicalCommandBatch:
        """Physics-frame re-apply: return the cached command without re-evaluation."""

        if self._commands is None:
            raise ConfigError(
                "ActionManager.applied() called before process()",
                code="CONFIG_OUT_OF_RANGE",
                path="applied",
            )
        return self._commands

    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        """There is no per-episode history here; process() replaces the command batch."""

        if mask is not None and mask.dtype != torch.bool:
            raise ConfigError(
                "reset mask must be a boolean tensor",
                code="CONFIG_OUT_OF_RANGE",
                path="mask",
            )
        return {}


__all__ = ["ActionManager"]
