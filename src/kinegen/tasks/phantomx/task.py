from __future__ import annotations

from collections.abc import Mapping
from typing import Any

import torch

from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.types import StepContext, TerminationResult
from kinegen.core.mdp.lib.metrics import body_lin_vel_b
from kinegen.tasks.locomotion import VelocityLocomotionTask
from kinegen.tasks.phantomx.commands import PhantomXVelocityCommandSource
from kinegen.tasks.phantomx.config import PHANTOMX_FEET, PhantomXTaskConfig, load_phantomx_training_config
from kinegen.tasks.phantomx.env_cfg import (
    PHANTOMX_POSE_FIELD,
    PHANTOMX_ROUGH_SCAN,
    build_phantomx_walk_cfg,
    phantomx_tile_complete,
)
from kinegen.tasks.phantomx.gait import RoughGait
from kinegen.tasks.phantomx.mdp_terms import _resolve_phantomx_spec_assets, collect_phantomx_metrics


class PhantomXTask(VelocityLocomotionTask):
    def __init__(
        self,
        params: PhantomXTaskConfig | DirectTaskConfig | None = None,
        *,
        control_dt: float | None = None,
        batch_size: int = 1,
        device: str | torch.device = "cpu",
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> None:
        terrain = self.height_field
        params = PhantomXTaskConfig.from_direct(PhantomXTaskConfig() if params is None else params)
        if control_dt is None:
            training = load_phantomx_training_config()
            control_dt = training.worker.physics_dt * training.worker.decimation[0]
        if control_dt <= 0.0:
            raise ValueError(f"control_dt must be positive, got {control_dt!r}")
        self.phantomx_config = params
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=PhantomXVelocityCommandSource(config=params, batch_size=batch_size, device=device),
            cfg_factory=lambda spec: build_phantomx_walk_cfg(
                params, spec, height_field=terrain.name if terrain else None
            ),
            task_config=params,
            observation_shapes=observation_shapes,
            height_field=terrain,
        )

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        context = self.context_with_command(context)
        metrics: dict[str, torch.Tensor | float] = dict(super().collect_metrics(context, terminations))
        if self.robot_spec is None:
            return metrics
        metrics.update(
            collect_phantomx_metrics(
                context,
                terminations,
                config=self.phantomx_config,
                robot_spec=self.robot_spec,
            )
        )
        return metrics


class PhantomXRoughTask(PhantomXTask):
    height_field = PHANTOMX_ROUGH_SCAN.fields[0]

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        self._gait: RoughGait | None = None
        super().__init__(*args, **kwargs)

    def on_reset(self, reset_mask: torch.Tensor, post_reset_values: Mapping[str, torch.Tensor]) -> dict[str, Any]:
        extras = super().on_reset(reset_mask, post_reset_values)
        self._gait_state(len(reset_mask), reset_mask.device).reset(reset_mask)
        return extras

    def _gait_state(self, size: int, device: torch.device) -> RoughGait:
        if self._gait is None or self._gait.duty.shape[0] != size:
            self._gait = RoughGait(size, device)
        return self._gait

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
        context = self.context_with_command(context)
        reward = super().compute_rewards(context, terminations)
        loaded = (
            torch.column_stack([context.transition_state[f"robot.body.{foot}.contact_force"] for foot in PHANTOMX_FEET])
            > 0.25
        )
        history = self._gait_state(self._batch_size, loaded.device)
        slots = context.slot_ids if context.slot_ids is not None else slice(None)
        previous = history.air_time[slots]
        dt = context.transition_dt if context.transition_dt is not None else self.control_dt
        landing = (loaded * (previous - 0.08).clamp(0.0, 0.30)).sum(dim=1)
        history.air_time[slots] = torch.where(loaded, 0.0, previous + dt)
        state = context.transition_state
        contacts = torch.column_stack([state[f"robot.body.{foot}.contact"] for foot in PHANTOMX_FEET]).float()
        poses = torch.stack([state[f"robot.body.{foot}.body_pose"] for foot in PHANTOMX_FEET], dim=1)
        assert self.robot_spec is not None
        base = _resolve_phantomx_spec_assets(self.robot_spec).base_entity
        gait = history.reward(
            contacts,
            poses,
            body_lin_vel_b(context, entity=base)[:, 0],
            state["velocity"][:, 0],
            state["robot.body.base_link.body_angular_velocity"],
            dt,
            context.slot_ids,
        )
        return reward + 0.01 * dt * landing + gait

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        pose = context.transition_state[PHANTOMX_POSE_FIELD]
        tipped = 1.0 - 2.0 * pose[:, 3:5].square().sum(dim=1) < 0.5
        low = context.transition_state["robot.body.base_link.ground_clearance"].flatten() < 0.052
        terminated = result.terminated | tipped | low
        complete = phantomx_tile_complete(pose[:, :2]) & ~terminated
        truncated = result.truncated | complete
        return TerminationResult(
            terminated,
            truncated,
            {**result.reason, "tipped": tipped, "low_clearance": low, "timeout": truncated, "tile_complete": complete},
        )


__all__ = ["PhantomXRoughTask", "PhantomXTask"]
