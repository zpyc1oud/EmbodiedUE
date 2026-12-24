from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any, cast, final

import torch
from typing_extensions import override

from kinegen.assets.robots.go2 import GO2_FEET
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.types import StepContext, TerminationResult
from kinegen.core.mdp.lib import metrics as mdp_metrics
from kinegen.core.mdp.lib.commands import UniformVelocityCommand, UniformVelocityCommandCfg
from kinegen.errors import ConfigError
from kinegen.tasks.evaluation import EvaluationSummary, TaskEvaluator
from kinegen.tasks.go2.config import SCAN, Go2CommandConfig, Go2TaskConfig
from kinegen.tasks.go2.env_cfg import build_go2_walk_cfg
from kinegen.tasks.locomotion import VelocityLocomotionTask, tile_complete_mask

_BASE_CONTACT_FIELD = "robot.body.base.contact_force"
_FOOT_CONTACT_FIELDS = tuple(f"robot.body.{name.lower()}.contact_force" for name in GO2_FEET)


def _published_command(ctx: StepContext) -> torch.Tensor:
    value = ctx.transition_state.get("velocity")
    if value is None:
        raise ConfigError(
            "missing published command channel 'velocity'",
            code="CONFIG_MISSING_FIELD",
            path="velocity",
        )
    return value.reshape(value.shape[0], -1)


def _foot_forces(state: Mapping[str, torch.Tensor]) -> torch.Tensor:
    return torch.cat([state[name].reshape(-1, 1) for name in _FOOT_CONTACT_FIELDS], dim=1)


def _velocity_command_cfg(cfg: Go2CommandConfig) -> UniformVelocityCommandCfg:
    return UniformVelocityCommandCfg(
        lin_vel_x=(cfg.lin_vel_x_min, cfg.lin_vel_x_max),
        lin_vel_y=(cfg.lin_vel_y_min, cfg.lin_vel_y_max),
        ang_vel_z=(cfg.ang_vel_z_min, cfg.ang_vel_z_max),
        heading=(cfg.heading_min, cfg.heading_max),
        heading_command=cfg.heading_command,
        heading_control_stiffness=cfg.heading_control_stiffness,
        rel_standing_envs=cfg.standing_probability,
        rel_heading_envs=1.0 if cfg.heading_command else 0.0,
        resampling_time_range=(cfg.resampling_time_s, cfg.resampling_time_s),
        channel_name="velocity",
    )


class Go2Task(VelocityLocomotionTask):
    def __init__(
        self,
        resolved_params: Go2TaskConfig,
        *,
        control_dt: float = 0.02,
        batch_size: int = 1,
        device: str = "cpu",
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> None:
        self._control_dt = float(control_dt)
        self.go2_config = resolved_params
        self._velocity_source = UniformVelocityCommand(
            cfg=_velocity_command_cfg(resolved_params.command),
            batch_size=batch_size,
            device=device,
            run_seed=42,
        )
        self._base_entity: RobotEntityCfg | None = None
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=self._velocity_source,
            cfg_factory=lambda spec: build_go2_walk_cfg(resolved_params, spec),
            task_config=resolved_params,
            observation_shapes=observation_shapes,
            height_field=SCAN.fields[0] if resolved_params.rough else None,
        )

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        if not self.go2_config.rough:
            return result
        complete = (
            tile_complete_mask(
                context.transition_state["robot.body.base.body_pose"][:, :2],
                edge_margin_m=0.0,
            )
            & ~result.terminated
        )
        truncated = result.truncated | complete
        return TerminationResult(
            result.terminated, truncated, {**result.reason, "timeout": truncated, "tile_complete": complete}
        )

    def align_batch(self, batch_size: int) -> None:
        super().align_batch(batch_size)
        source = self.command_source
        if isinstance(source, UniformVelocityCommand):
            self._velocity_source = source

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        context = self.context_with_command(context)
        metrics: dict[str, torch.Tensor | float] = dict(super().collect_metrics(context, terminations))
        if self.robot_spec is None:
            return metrics
        if self._base_entity is None:
            base = RobotEntityCfg(body_names="base")
            base.resolve(self.robot_spec)
            self._base_entity = base
        base = self._base_entity
        vel_b = mdp_metrics.body_lin_vel_b(context, entity=base)
        ang_b = mdp_metrics.body_ang_vel_b(context, entity=base)
        cmd = _published_command(context)
        pose = context.transition_state["robot.body.base.body_pose"].reshape(-1, 7)
        base_force = context.transition_state[_BASE_CONTACT_FIELD].reshape(-1)
        foot_contact = (_foot_forces(context.transition_state) > self.go2_config.foot_contact_force_threshold).float()
        metrics.update(
            {
                "go2/forward_velocity": vel_b[:, 0],
                "go2/lateral_velocity": vel_b[:, 1],
                "go2/yaw_rate": ang_b[:, 2],
                "go2/body_height": pose[:, 2],
                "go2/linear_velocity_error": torch.linalg.vector_norm(vel_b[:, :2] - cmd[:, :2], dim=1),
                "go2/yaw_rate_error": (ang_b[:, 2] - cmd[:, 2]).abs(),
                "go2/base_contact_force": base_force,
                "go2/base_contact": (base_force > self.go2_config.base_contact_force_threshold).float(),
                "go2/calf_contact_fraction": foot_contact.mean(dim=1),
            }
        )
        return metrics


@dataclass(frozen=True, slots=True)
class Go2EvaluationResult:
    task_id: str
    checkpoint: Path
    steps: int
    completed_episodes: int
    mean_episode_length: float
    mean_reward: float
    measured_seconds: float
    mean_planar_error_mps: float
    mean_yaw_error_rad_s: float
    mean_body_height_m: float
    base_contact_rate: float


@final
class Go2Evaluator(TaskEvaluator):
    def __init__(self, sample_hz: float) -> None:
        self._sample_hz = sample_hz
        self._measured_s = 0.0
        self._xy_err_sum = 0.0
        self._yaw_err_sum = 0.0
        self._height_sum = 0.0
        self._base_contact_episodes = 0
        self._completed = 0

    @override
    def observe(
        self,
        observations: Mapping[str, torch.Tensor],
        actions: torch.Tensor,
        metrics: Mapping[str, object],
        rewards: torch.Tensor,
        dones: torch.Tensor,
        terminal_episode_lengths: torch.Tensor,
    ) -> None:
        del observations, actions, rewards, terminal_episode_lengths
        dt = float(cast(float, metrics.get("transition_dt_s", 1.0 / self._sample_hz)))
        self._measured_s += dt

        def metric(key: str) -> torch.Tensor:
            value = metrics[f"go2/{key}"]
            if not isinstance(value, torch.Tensor):
                raise TypeError(f"Go2 metric {key} must be a tensor")
            return value

        xy_err = metric("linear_velocity_error")
        yaw_err = metric("yaw_rate_error")
        height = metric("body_height")
        base_contact = metric("base_contact")
        self._xy_err_sum += float(xy_err.mean().item()) * dt
        self._yaw_err_sum += float(yaw_err.mean().item()) * dt
        self._height_sum += float(height.mean().item()) * dt
        completed = dones.bool()
        if bool(completed.any()):
            self._completed += int(completed.sum().item())
            self._base_contact_episodes += int((base_contact[completed] > 0.5).sum().item())

    @override
    def finish(self, summary: EvaluationSummary) -> Go2EvaluationResult:
        denom = max(self._measured_s, 1e-9)
        episodes = max(self._completed, 1)
        return Go2EvaluationResult(
            task_id=summary.task_id,
            checkpoint=summary.checkpoint,
            steps=summary.steps,
            completed_episodes=summary.completed_episodes,
            mean_episode_length=summary.mean_episode_length,
            mean_reward=summary.mean_reward,
            measured_seconds=self._measured_s,
            mean_planar_error_mps=self._xy_err_sum / denom,
            mean_yaw_error_rad_s=self._yaw_err_sum / denom,
            mean_body_height_m=self._height_sum / denom,
            base_contact_rate=self._base_contact_episodes / episodes if self._completed else 0.0,
        )


def format_go2_evaluation(result: Any) -> str:
    typed = cast(Go2EvaluationResult, result)
    return (
        f"[VERIFY] task={typed.task_id} checkpoint={typed.checkpoint} steps={typed.steps} "
        f"episodes={typed.completed_episodes} episode_length={typed.mean_episode_length:.3f} "
        f"xy_err_mps={typed.mean_planar_error_mps:.4f} yaw_err_rad_s={typed.mean_yaw_error_rad_s:.4f} "
        f"body_height_m={typed.mean_body_height_m:.4f} base_contact_rate={typed.base_contact_rate:.4f} "
        f"mean_reward={typed.mean_reward:.6f} shutdown=PASS"
    )


__all__ = [
    "Go2EvaluationResult",
    "Go2Evaluator",
    "Go2Task",
    "format_go2_evaluation",
]
