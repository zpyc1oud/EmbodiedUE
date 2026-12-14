from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl import DirectTask
from uerl.core.config import DirectTaskConfig
from uerl.core.direct import PhysicalCommandBatch
from uerl.core.direct.types import StepContext, TerminationResult


class PythonOnlyTask(DirectTask):
    """A minimal custom Task with Python action/observation/reward functions."""

    def __init__(self) -> None:
        super().__init__(DirectTaskConfig())

    def preprocess_actions(
        self,
        policy_actions: torch.Tensor,
        raw_state: Mapping[str, torch.Tensor],
    ) -> PhysicalCommandBatch:
        del raw_state
        return PhysicalCommandBatch({"test.command": policy_actions})

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> dict[str, torch.Tensor]:
        del state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
        return {"policy": raw_state["test.state"]}

    def compute_rewards(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> torch.Tensor:
        del context, terminations
        return torch.ones(1)

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        mask = torch.zeros_like(context.episode_steps, dtype=torch.bool)
        return TerminationResult(mask, mask)
