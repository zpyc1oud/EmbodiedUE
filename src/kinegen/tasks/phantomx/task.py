"""Flat-ground PhantomX walking with a velocity command and task metrics."""

from __future__ import annotations

from collections.abc import Mapping
from typing import Protocol, runtime_checkable

import torch

from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.task import CommandSource
from kinegen.core.direct.types import SessionSchema, StepContext, TerminationResult
from kinegen.core.inputs import InputField
from kinegen.tasks.phantomx.commands import PhantomXVelocityCommandSource
from kinegen.tasks.phantomx.composed import build_phantomx_walk_cfg
from kinegen.tasks.phantomx.config import PhantomXTaskConfig, load_phantomx_training_config
from kinegen.tasks.phantomx.mdp_terms import collect_phantomx_metrics


@runtime_checkable
class _BatchResizableCommandSource(Protocol):
    def with_batch_size(self, batch_size: int) -> CommandSource:
        pass


class PhantomXTask(ManagerBasedTask):
    """Manager-based walking task that refreshes the ``velocity`` command channel each step."""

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
            extra_field_widths={terrain.name: terrain.shape[0]} if terrain else None,
            task_config=params,
            observation_shapes=observation_shapes,
        )

    height_field: InputField | None = None

    @property
    def schema(self) -> SessionSchema:
        schema = super().schema
        if self.height_field is None or self.robot_spec is None:
            return schema
        return SessionSchema((*schema.state_requirements, self.height_field.to_mapping()), schema.action_schema)

    def align_batch(self, batch_size: int) -> None:
        super().align_batch(batch_size)
        source = self.command_source
        if not isinstance(source, _BatchResizableCommandSource):
            return
        rebuilt = source.with_batch_size(batch_size)
        if rebuilt is not source:
            self.use_command_source(rebuilt)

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


__all__ = ["PhantomXTask"]
