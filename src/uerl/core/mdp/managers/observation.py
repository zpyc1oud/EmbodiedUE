"""Observation manager: compile term declarations once; evaluate the shared plan.

``manager.plan`` is the object export must ship — training and deploy share the
same ``ObservationPlan`` instance (object identity, not a rebuild).
"""

from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl.core.config.robot import RobotSpec
from uerl.core.direct.robot_observation import ObservationShapeTable
from uerl.core.mdp.compile_observation import compile_observation_plan
from uerl.core.mdp.executor import PlanExecutor, PlanInputs
from uerl.core.mdp.plan import ObservationPlan
from uerl.core.mdp.terms import ObservationCfg


class ObservationManager:
    """Compile observation terms into a plan and evaluate it each control step."""

    def __init__(
        self,
        cfg: ObservationCfg,
        spec: RobotSpec,
        *,
        policy_width: int,
        observation_shapes: ObservationShapeTable,
        command_channels: Mapping[str, int] | None = None,
        extra_field_widths: Mapping[str, int] | None = None,
    ) -> None:
        self._plan = compile_observation_plan(
            cfg,
            spec,
            policy_width=policy_width,
            observation_shapes=observation_shapes,
            extra_field_widths=extra_field_widths,
        )
        self._executor = PlanExecutor(self._plan, command_channels=command_channels)

    @property
    def plan(self) -> ObservationPlan:
        """Return the compiled plan object that export must ship unchanged."""

        return self._plan

    @property
    def group_widths(self) -> Mapping[str, int]:
        return self._plan.group_widths

    def compute(self, inputs: PlanInputs) -> Mapping[str, torch.Tensor]:
        return self._executor.execute(inputs)

    def compute_raw(
        self,
        raw_state: Mapping[str, torch.Tensor],
        commands: Mapping[str, torch.Tensor],
        previous_action: torch.Tensor | None = None,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> dict[str, torch.Tensor]:
        """Evaluate the plan directly without allocating an intermediate PlanInputs wrapper."""

        return self._executor.execute_raw(
            raw_state,
            commands,
            previous_action=previous_action,
            control_frame_dt=control_frame_dt,
            episode_elapsed_s=episode_elapsed_s,
        )

    def reset(self, mask: torch.Tensor | None = None) -> None:
        """No-op: observation history was cancelled (ticket 10); kept for API stability."""

        del mask


__all__ = ["ObservationManager"]
