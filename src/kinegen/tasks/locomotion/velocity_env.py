from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
from typing import Protocol, runtime_checkable

import torch

from kinegen.core.config import RslRlRunnerConfig
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.task import CommandSource, DirectTaskCfg
from kinegen.core.direct.types import SessionSchema
from kinegen.core.inputs import InputField
from kinegen.core.mdp.terms import ActionCfg, ActionTermCfg
from kinegen.policy.artifact import ControlChannelSpec, ControlInterface, LocomotionMapping


@runtime_checkable
class BatchResizableCommandSource(Protocol):
    def with_batch_size(self, batch_size: int) -> CommandSource: ...


def build_position_action_cfg(robot_spec: RobotSpec, *, action_clip: float) -> ActionCfg:
    """Build standard position-target action config across all robot actuators."""
    clip = (-action_clip, action_clip)
    terms: dict[str, ActionTermCfg] = {}
    for actuator in robot_spec.actuators:
        terms[actuator.joint] = ActionTermCfg(
            entity=RobotEntityCfg(joint_names=actuator.joint),
            target_mode="position",
            clip=clip,
            scale=actuator.action_scale,
            use_default_offset=True,
        )
    return ActionCfg(terms=terms)


def build_planar_locomotion_interface(
    *,
    lin_x_range: tuple[float, float],
    lin_y_range: tuple[float, float],
    ang_z_range: tuple[float, float],
) -> ControlInterface:
    """Build the standard 3-axis planar velocity ControlInterface metadata."""
    return ControlInterface(
        kind="planar_locomotion",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=3,
                default_values=(0.0, 0.0, 0.0),
                recommended_min=(
                    min(0.0, lin_x_range[0]),
                    min(0.0, lin_y_range[0]),
                    min(0.0, ang_z_range[0]),
                ),
                recommended_max=(
                    max(0.0, lin_x_range[1]),
                    max(0.0, lin_y_range[1]),
                    max(0.0, ang_z_range[1]),
                ),
                units=("m/s", "m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            lateral_index=1,
            yaw_rate_index=2,
        ),
    )


def build_rsl_rl_ppo_cfg(
    *,
    experiment_name: str,
    max_iterations: int,
    hidden_dims: Sequence[int],
    run_name: str | None = None,
    rollout_length: int = 24,
    device: str = "auto",
    save_interval: int = 50,
    init_std: float = 1.0,
    activation: str = "elu",
    learning_rate: float = 0.001,
    gamma: float = 0.99,
    lam: float = 0.95,
    num_learning_epochs: int = 5,
    num_mini_batches: int = 4,
    clip_param: float = 0.2,
    entropy_coef: float = 0.01,
    obs_normalization: bool = False,
    extra_parameters: Mapping[str, object] | None = None,
) -> RslRlRunnerConfig:
    """Build a standard RSL-RL PPO runner configuration for locomotion tasks."""
    params: dict[str, object] = {
        "experiment_name": experiment_name,
        "run_name": run_name or experiment_name,
        "hidden_dims": list(hidden_dims),
        "activation": activation,
        "learning_rate": learning_rate,
        "gamma": gamma,
        "lam": lam,
        "save_interval": save_interval,
        "init_std": init_std,
        "num_learning_epochs": num_learning_epochs,
        "num_mini_batches": num_mini_batches,
        "clip_param": clip_param,
        "entropy_coef": entropy_coef,
        "obs_normalization": obs_normalization,
        "value_loss_coef": 1.0,
        "use_clipped_value_loss": True,
        "schedule": "adaptive",
        "desired_kl": 0.01,
        "max_grad_norm": 1.0,
    }
    if extra_parameters:
        params.update(extra_parameters)
    return RslRlRunnerConfig(
        rollout_length=rollout_length,
        max_iterations=max_iterations,
        device=device,
        parameters=params,
    )


class VelocityLocomotionTask(ManagerBasedTask):
    """Shared base class for velocity-tracked legged locomotion tasks."""

    height_field: InputField | None = None

    def __init__(
        self,
        *,
        robot_spec: RobotSpec | None,
        control_dt: float,
        batch_size: int,
        device: str | torch.device,
        command_source: CommandSource,
        cfg_factory: Callable[[RobotSpec], DirectTaskCfg],
        task_config: DirectTaskConfig,
        observation_shapes: ObservationShapeTable | None = None,
        height_field: InputField | None = None,
    ) -> None:
        if height_field is not None:
            self.height_field = height_field
        terrain = self.height_field
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=command_source,
            cfg_factory=cfg_factory,
            extra_field_widths={terrain.name: terrain.shape[0]} if terrain is not None else None,
            task_config=task_config,
            observation_shapes=observation_shapes,
        )

    @property
    def schema(self) -> SessionSchema:
        schema = super().schema
        if self.height_field is None or self.robot_spec is None:
            return schema
        return SessionSchema((*schema.state_requirements, self.height_field.to_mapping()), schema.action_schema)

    def align_batch(self, batch_size: int) -> None:
        super().align_batch(batch_size)
        source = self.command_source
        if isinstance(source, BatchResizableCommandSource):
            rebuilt = source.with_batch_size(batch_size)
            if rebuilt is not source:
                self.use_command_source(rebuilt)


__all__ = [
    "BatchResizableCommandSource",
    "VelocityLocomotionTask",
    "build_planar_locomotion_interface",
    "build_position_action_cfg",
    "build_rsl_rl_ppo_cfg",
]
