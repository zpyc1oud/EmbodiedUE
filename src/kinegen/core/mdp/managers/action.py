"""Two-phase action manager: process once per control step, re-apply per physics frame.

``process`` evaluates the compiled action plan and caches the physical command.
``applied`` returns that cached batch without re-evaluating the plan — matching
the UE provider contract of re-applying the same command each physics substep
rather than recomputing it.
"""

from __future__ import annotations

from typing import Any

import torch

from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.types import PhysicalCommandBatch
from kinegen.core.mdp.compile_action import compile_action_plan
from kinegen.core.mdp.executor import ActionPlanExecutor
from kinegen.core.mdp.plan import ActionPlan
from kinegen.core.mdp.terms import ActionCfg, ActionTermCfg
from kinegen.errors import ConfigError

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
        return list(self._term_names)

    @property
    def plan(self) -> ActionPlan:
        return self._plan

    @property
    def total_action_dim(self) -> int:
        return self._plan.policy_width

    @property
    def policy_width(self) -> int:
        return self._plan.policy_width

    @property
    def action_term_dim(self) -> list[int]:
        return list(self._action_term_dim)

    def get_term_cfg(self, name: str) -> ActionTermCfg:
        term = self._term_cfgs.get(name)
        if term is None:
            raise ConfigError(
                f"unknown action term {name!r}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"terms.{name}",
            )
        return term

    def process(self, policy_actions: torch.Tensor) -> PhysicalCommandBatch:
        self._commands = self._executor.execute(policy_actions)
        return self._commands

    def applied(self) -> PhysicalCommandBatch:
        if self._commands is None:
            raise ConfigError(
                "ActionManager.applied() called before process()",
                code="CONFIG_OUT_OF_RANGE",
                path="applied",
            )
        return self._commands

    def reset(self, mask: torch.Tensor | None = None) -> dict[str, Any]:
        if mask is not None and mask.dtype != torch.bool:
            raise ConfigError(
                "reset mask must be a boolean tensor",
                code="CONFIG_OUT_OF_RANGE",
                path="mask",
            )
        return {}


__all__ = ["ActionManager"]
